/* Console Gyro Bridge: derived from sys-con 22375b2e054f78bb0c321f970fc0e9592e5d77ef.
 * GPL-3.0; see LICENSE and UPSTREAM.md. Rumble hooks removed, handheld motion added.
 * Client clones and domain copies remain proxied; data views are process-owned.
 */
/*
 * HidMitmServer - a hand-written, libnx-native HID MITM server.
 *
 * This is the ATMOSPHERE=0 counterpart of src/platform/ams/HidMitm{Service,Module}, which
 * rely on libstratosphere's sf::hipc::ServerManager. libstratosphere is not available in the
 * libnx build, so this reimplements exactly what sys-con needs on plain libnx primitives:
 *
 *   - install a MITM on the "hid" service via Atmosphere's sm tipc extensions (sm_mitm.*),
 *   - run a single-thread svcReplyAndReceive loop over: the mitm port, the ShouldMitm query
 *     handle, and every accepted session (+ the IAppletResource sub-sessions we hand out),
 *   - hook `hid` cmd 0 CreateAppletResource (return our own IAppletResource sub-session) and
 *     IAppletResource cmd 0 GetSharedMemoryHandle (return the fake HID shared memory),
 *   - intercept only the selected handheld motion commands; forward rumble unchanged,
 *   - answer ConvertCurrentObjectToDomain ourselves so the session and its forward become
 *     domains together and share one object-id space (see HookConvertToDomain),
 *   - forward every other command to the real service, tagging the PID like Atmosphere does.
 *
 * CloneCurrentObject(Ex) shares a domain map only when cloning an existing domain.
 *
 * The fake shared-memory data plane (HidSharedMemoryManager) is shared unchanged with the
 * ams build. Reference: libstratosphere sf_hipc_server_session_manager.cpp (ForwardRequest /
 * PreProcessCommandBufferForMitm), sf_hipc_mitm_query_api.cpp (ShouldMitm), and
 * src/platform/ams/HidMitmService.cpp.
 */
#include "HidMitm.h"
#include "sm_mitm.h"
#include "mitm_bootstrap.h"
#include "SwitchMITMManager.h"
#include "session_state.hpp"
#include "resource_setup.hpp"

#include <vector>
#include <memory>
#include <cstring>
#include <algorithm>
#include <atomic>

namespace syscon::hid::mitm
{
    namespace
    {
        // Atmosphere tags a forwarded MITM request's PID so the real service still sees the
        // original client. (sf_hipc_server_session_manager.cpp PreProcessCommandBufferForMitm)
        constexpr u64 MitmProcessIdTag = 0xFFFE000000000000ul;
        constexpr u64 ProcessIdMask = 0x0000FFFFFFFFFFFFul;

        constexpr size_t MaxHandles = 0x40; // port + query + sessions/sub-sessions
        constexpr int ThreadPriority = 0x20;
        constexpr int ThreadCpuId = 3;

        // Pointer buffer used when forwarding a request that carries recv-statics (see
        // ForwardAndReply). A single buffer is safe: forwarding is synchronous on this one
        // server thread.
        alignas(0x10) u8 g_pointer_buffer[0x1000];

        // Native HID calls reuse TLS. Stage the game reply until the receive loop sends it.
        alignas(0x10) u8 g_reply[0x100];

        /* -------- TLS / CMIF helpers -------- */

        const CmifInHeader *GetInHeader(const HipcParsedRequest &r, const void *base)
        {
            return static_cast<const CmifInHeader *>(cmifGetAlignedDataStart(r.data.data_words, const_cast<void *>(base)));
        }

        const CmifDomainInHeader *GetDomainInHeader(const HipcParsedRequest &r, const void *base)
        {
            return static_cast<const CmifDomainInHeader *>(cmifGetAlignedDataStart(r.data.data_words, const_cast<void *>(base)));
        }

        // Lay out a CMIF reply: [CmifDomainOutHeader] + CmifOutHeader + out_data +
        // [object ids], plus the handles. Returns a pointer to the out_data region.
        void *BuildReply(bool domain, Result rc, u32 out_data_size, u32 num_objects, const u32 *objects,
                         u32 num_copy, const Handle *copy, u32 num_move, const Handle *move)
        {
            void *base = g_reply;
            u32 raw_size = 16 + static_cast<u32>(sizeof(CmifOutHeader)) + out_data_size;
            if (domain)
                raw_size += static_cast<u32>(sizeof(CmifDomainOutHeader)) + num_objects * static_cast<u32>(sizeof(u32));

            HipcRequest req = hipcMakeRequestInline(base,
                                                    .type = CmifCommandType_Invalid,
                                                    .num_data_words = (raw_size + 3) / 4,
                                                    .num_copy_handles = num_copy,
                                                    .num_move_handles = num_move, );

            for (u32 i = 0; i < num_copy; i++)
                req.copy_handles[i] = copy[i];
            for (u32 i = 0; i < num_move; i++)
                req.move_handles[i] = move[i];

            u8 *cursor = static_cast<u8 *>(cmifGetAlignedDataStart(req.data_words, base));
            if (domain)
            {
                CmifDomainOutHeader *domain_hdr = reinterpret_cast<CmifDomainOutHeader *>(cursor);
                domain_hdr->num_out_objects = num_objects;
                domain_hdr->padding[0] = domain_hdr->padding[1] = domain_hdr->padding[2] = 0;
                cursor += sizeof(CmifDomainOutHeader);
            }

            CmifOutHeader *hdr = reinterpret_cast<CmifOutHeader *>(cursor);
            hdr->magic = CMIF_OUT_HEADER_MAGIC;
            hdr->version = 0;
            hdr->result = rc;
            hdr->token = 0;

            void *out_data = static_cast<void *>(hdr + 1);
            u32 *out_objects = reinterpret_cast<u32 *>(static_cast<u8 *>(out_data) + out_data_size);
            for (u32 i = 0; i < num_objects; i++)
                out_objects[i] = objects[i];

            return out_data;
        }

        void *BuildCmifReply(u32 out_data_size, u32 num_copy, const Handle *copy, u32 num_move, const Handle *move)
        {
            return BuildReply(false, 0, out_data_size, 0, nullptr, num_copy, copy, num_move, move);
        }

        void *BuildCmifDomainReply(u32 out_data_size, u32 num_objects, const u32 *objects, u32 num_copy, const Handle *copy)
        {
            return BuildReply(true, 0, out_data_size, num_objects, objects, num_copy, copy, 0, nullptr);
        }

        // A CMIF reply carrying only a (failure) result code and no out-data/handles. The
        // reply to a domain request keeps the domain header: that is how the client reads it.
        void BuildCmifReplyResult(Result rc, bool domain = false)
        {
            BuildReply(domain, rc, 0, 0, nullptr, 0, nullptr, 0, nullptr);
        }

        // A successful reply carrying nothing but out-data, whichever shape the session has.
        void *BuildCmifDataReply(u32 out_data_size, bool domain)
        {
            if (domain)
                return BuildCmifDomainReply(out_data_size, 0, nullptr, 0, nullptr);
            return BuildCmifReply(out_data_size, 0, nullptr, 0, nullptr);
        }

        /* -------- session table -------- */

        using gyro::SessionKind;
        using gyro::DomainObject;

        // An object hosted in a session the client turned into a domain. Its id is the one the
        // real service handed out for the matching real object, which is what lets every
        // domain request we do not hook be forwarded byte for byte.
        struct Session : gyro::SessionState
        {
            Handle handle;
            Service forward;                             // owned real session of either kind
            SysconMitmProcessInfo info;                  // valid for Hid sessions
            bool accepted_root=false;                   // came from smMitmAcknowledgeSession
        };

        class Server
        {
        public:
            void Run();
            void RequestStop() { m_stop = true; }

        private:
            void AcceptNewSession();
            bool ProcessQuery(); // returns true if a reply was staged in g_reply
            void SaveRequest() { std::memcpy(m_request, armGetTls(), sizeof(m_request)); }
            void RestoreRequest() { std::memcpy(armGetTls(), m_request, sizeof(m_request)); }
            bool ProcessSession(s32 idx); // returns true if a reply was staged in g_reply
            bool ProcessRequest(s32 idx, const HipcParsedRequest &r);
            bool ProcessDomainRequest(s32 idx, const HipcParsedRequest &r);
            bool ForwardAndReply(const HipcParsedRequest &r, Handle forward_session, bool domain_reply);
            bool HookConvertToDomain(s32 idx);
            bool HookClone(s32 idx, const HipcParsedRequest &r, u32 command);
            bool ReplyProxy(Session &sub);
            bool HookCreateAppletResource(s32 idx, u64 aruid);
            bool HookGetSharedMemoryHandle(const std::shared_ptr<HidSharedMemoryEntry> &entry, bool domain);
            bool HookMotion(Handle forward, u64 pid, const HipcParsedRequest &r, u32 command, bool domain);
            bool HookConsoleSensor(Service &forward, u64 pid, const HipcParsedRequest &r, u32 command, bool domain);
            const void *GetInData(const HipcParsedRequest &r, bool domain);
            Handle ForwardSessionFor(const Session &s);
            static DomainObject *FindDomainObject(Session &s, u32 object_id);
            bool AddSession(const Session &s);
            void CloseSessionAt(s32 idx);

            // Native IPC may reuse TLS before forwarding. Keep the client packet intact.
            alignas(0x10) u8 m_request[0x100];
            Handle m_port = INVALID_HANDLE;
            Handle m_query = INVALID_HANDLE;
            std::vector<Handle> m_handles;   // [0]=port, [1]=query, [2+]=sessions
            std::vector<Session> m_sessions; // aligned with m_handles[2..]
            // Copy handles from a forwarded reply. The kernel duplicates them to the client
            // when we reply, so we own our copies and must close them once the reply is sent
            // (drained at the top of the loop, right after svcReplyAndReceive).
            std::vector<Handle> m_pending_close;
            std::atomic<bool> m_stop{false};
        };

        bool Server::AddSession(const Session &s)
        {
            if (m_handles.size() >= MaxHandles)
            {
                svcCloseHandle(s.handle);
                return false;
            }
            m_handles.push_back(s.handle);
            m_sessions.push_back(s);
            return true;
        }

        void Server::CloseSessionAt(s32 idx)
        {
            Session &s = m_sessions[idx - 2];
            const u64 closing_pid=s.info.process_id;
            auto &manager=HidSharedMemoryManager::GetHidSharedMemoryManager();
            if(s.accepted_root) manager.MarkRootSessionClosed(closing_pid);
            bool last_for_pid=true;
            for(size_t i=0;i<m_sessions.size();i++)
                if(i!=static_cast<size_t>(idx-2) && m_sessions[i].info.process_id==closing_pid) {
                    last_for_pid=false;
                    break;
                }
            bool released=false;
            if(last_for_pid) {
                // Retire the reclaimed BOTW generation before forwarding its last close.
                // Other games may legally keep reading an already mapped shared memory.
                released=manager.ReleaseAfterLastSession(closing_pid);
            }
            // A domain clone's other sessions still own their map and real domain.
            if (serviceIsActive(&s.forward)) {
                if(released && !s.is_domain && s.forward.own_handle && !s.forward.object_id) {
                    // The client is already gone and BOTW teardown can leave native HID's
                    // synchronous CMIF Close waiting forever. Kernel close is sufficient.
                    svcCloseHandle(s.forward.session);
                    s.forward={};
                } else serviceClose(&s.forward);
            }

            svcCloseHandle(s.handle);
            m_handles.erase(m_handles.begin() + idx);
            m_sessions.erase(m_sessions.begin() + (idx - 2));
        }

        Handle Server::ForwardSessionFor(const Session &s)
        {
            return s.forward.session;
        }

        DomainObject *Server::FindDomainObject(Session &s, u32 object_id)
        {
            return s.Find(object_id);
        }

        void Server::AcceptNewSession()
        {
            Handle session_h;
            Result rc = svcAcceptSession(&session_h, m_port);
            if (R_FAILED(rc)) return;

            Session s = {};
            s.handle = session_h;
            s.kind = SessionKind::Hid;
            s.accepted_root = true;

            rc = smMitmAcknowledgeSession(&s.forward, &s.info, smEncodeName("hid"));
            if (R_FAILED(rc))
            {
                svcCloseHandle(session_h);
                return;
            }

            if(!AddSession(s)) serviceClose(&s.forward);
        }

        /*
         * The peer on this handle is sm itself, asking whether to intercept a process that is
         * acquiring 'hid'. Every service acquisition on the console is blocked behind the
         * answer, so a reply of the wrong shape - or a reply to a message that must not get
         * one, such as a session close - deadlocks the whole system with the kernel still
         * running. Anything not positively recognised is therefore left unanswered rather
         * than answered with an invented CMIF payload.
         */
        bool Server::ProcessQuery()
        {
            HipcParsedRequest r = hipcParseRequest(m_request);

            switch (r.meta.type)
            {
                case CmifCommandType_Request:
                case CmifCommandType_RequestWithContext:
                {
                    const CmifInHeader *in = GetInHeader(r, m_request);
                    if (in->magic != CMIF_IN_HEADER_MAGIC || in->command_id != 65000) // ShouldMitm
                        return false;

                    const SysconMitmProcessInfo *info = reinterpret_cast<const SysconMitmProcessInfo *>(in + 1);
                    bool *out = static_cast<bool *>(BuildCmifReply(sizeof(bool), 0, nullptr, 0, nullptr));
                    *out = HidSharedMemoryManager::ShouldMitm(info->program_id);
                    return true;
                }

                case CmifCommandType_Control:
                case CmifCommandType_ControlWithContext:
                {
                    const CmifInHeader *in = GetInHeader(r, m_request);
                    if (in->magic == CMIF_IN_HEADER_MAGIC && in->command_id == 3) // QueryPointerBufferSize
                    {
                        u16 *out = static_cast<u16 *>(BuildCmifReply(sizeof(u16), 0, nullptr, 0, nullptr));
                        *out = 0;
                        return true;
                    }

                    return false;
                }

                default:

                    return false;
            }
        }

        bool Server::ForwardAndReply(const HipcParsedRequest &r, Handle forward_session, bool domain_reply)
        {
            u8 *base = m_request;

            // Tag the PID so the real service still attributes the request to the original client.
            if (r.meta.send_pid)
            {
                auto *descriptor=base+sizeof(HipcHeader)+sizeof(HipcSpecialHeader);
                const u64 pid=MitmProcessIdTag | (r.pid & ProcessIdMask);
                std::memcpy(descriptor,&pid,sizeof(pid));
            }

            // Redirect any pointer (recv-static) output into our own pointer buffer.
            if (r.meta.num_recv_statics)
            {
                reinterpret_cast<HipcHeader *>(base)->recv_static_mode = 2;
                const uintptr_t off = reinterpret_cast<uintptr_t>(r.data.recv_list) - reinterpret_cast<uintptr_t>(base);
                *reinterpret_cast<HipcRecvListEntry *>(base + off) = hipcMakeRecvStatic(g_pointer_buffer, sizeof(g_pointer_buffer));
            }

            // Forward the saved request after tagging its client PID and receive buffer.
            RestoreRequest();
            Result rc = svcSendSyncRequest(forward_session);

            // Preserve the reply across any subsequent bridge IPC on this thread.
            std::memcpy(g_reply, armGetTls(), sizeof(g_reply));
            // Received copy-handles belong to this server. Forwarding copied them again;
            // close our copies on both success and failure (Atmosphere ForwardRequest).
            for (u32 i=0; i<r.meta.num_copy_handles; ++i) svcCloseHandle(r.data.copy_handles[i]);

            if (R_FAILED(rc))
            {
                BuildCmifReplyResult(rc, domain_reply);
                return true;
            }

            // Reply it verbatim. Any copy handles in it are duplicated to the client when we
            // reply, so our own copies have to be closed once that has happened.
            HipcResponse resp = hipcParseResponse(g_reply);
            for (u32 i = 0; i < resp.num_copy_handles; i++)
                m_pending_close.push_back(resp.copy_handles[i]);
            return true;
        }

        /*
         * Turn the session into a domain the same way libstratosphere does for a mitm session
         * (HipcManager::ConvertCurrentObjectToDomain): convert the forward service too, and
         * adopt the object id the real service reserved for it instead of allocating our own.
         * Both domains then name the same objects by the same ids, which is what makes every
         * unhooked domain request forwardable verbatim. Forwarding this command instead would
         * leave our side a plain session answering domain requests it cannot parse.
         * (The ams flavour runs with MaxDomains = 0, so there a conversion is refused.)
         */
        bool Server::HookConvertToDomain(s32 idx)
        {
            Session &s = m_sessions[idx - 2];

            if (s.is_domain)
            {
                BuildCmifReplyResult(MAKERESULT(11, 403));
                return true;
            }

            Result rc = serviceConvertToDomain(&s.forward);
            if (R_FAILED(rc))
            {
                BuildCmifReplyResult(rc);
                return true;
            }

            const u32 object_id = s.forward.object_id;
            s.Convert(object_id);

            u32 *out = static_cast<u32 *>(BuildCmifReply(sizeof(u32), 0, nullptr, 0, nullptr));
            *out = object_id;
            return true;
        }

        bool Server::ReplyProxy(Session &sub)
        {
            Handle cli_h=INVALID_HANDLE;
            Result rc=svcCreateSession(&sub.handle,&cli_h,0,0);
            if(R_FAILED(rc)) {
                serviceClose(&sub.forward); BuildCmifReplyResult(rc); return true;
            }
            if(!AddSession(sub)) {
                svcCloseHandle(cli_h); serviceClose(&sub.forward);
                BuildCmifReplyResult(MAKERESULT(11,403)); return true;
            }
            BuildCmifReply(0,0,nullptr,1,&cli_h);
            return true;
        }

        bool Server::HookClone(s32 idx, const HipcParsedRequest &r, u32 command)
        {
            // Snapshot before AddSession can reallocate the session table.
            const Session original=m_sessions[idx-2];
            Session sub{}; sub.info=original.info;
            Result rc=0;
            if(command==1) { // CopyFromCurrentDomain
                if(!original.is_domain) return ForwardAndReply(r,original.forward.session,false);
                u32 object_id=0; std::memcpy(&object_id,GetInHeader(r,m_request)+1,sizeof(object_id));
                auto *object=FindDomainObject(m_sessions[idx-2],object_id);
                if(!object) return ForwardAndReply(r,original.forward.session,false);
                sub.kind=object->kind; sub.entry=object->entry;
                Handle handle=INVALID_HANDLE;
                rc=cmifCopyFromCurrentDomain(original.forward.session,object_id,&handle);
                Service forward=original.forward;
                if(R_SUCCEEDED(rc)) serviceCreateNonDomainSubservice(&sub.forward,&forward,handle);
            } else {
                sub.kind=original.kind; sub.entry=original.entry;
                sub.is_domain=original.is_domain; sub.objects=original.objects;
                Service forward=original.forward;
                if(command==4) {
                    u32 tag=0; std::memcpy(&tag,GetInHeader(r,m_request)+1,sizeof(tag));
                    rc=serviceCloneEx(&forward,tag,&sub.forward);
                } else rc=serviceClone(&forward,&sub.forward);
            }
            if(R_FAILED(rc)) { BuildCmifReplyResult(rc); return true; }
            return ReplyProxy(sub);
        }

        bool Server::HookCreateAppletResource(s32 idx, u64 aruid)
        {
            // Copy what we need before AddSession() below, which may reallocate m_sessions
            // and invalidate any reference into it.
            Service forward = m_sessions[idx - 2].forward;
            const u64 program_id = m_sessions[idx - 2].info.program_id;
            const u64 process_id = m_sessions[idx - 2].info.process_id;
            const bool domain = m_sessions[idx - 2].is_domain;

            auto &manager=HidSharedMemoryManager::GetHidSharedMemoryManager();
            std::shared_ptr<HidSharedMemoryEntry> entry;
            Service client_resource{};
            const Result create_rc=gyro::open_resource(client_resource,entry,
                [&]{ manager.PrepareResource(aruid,process_id); },
                [&](Service &client){ return CreateClientAppletResource(&forward,aruid,process_id,&client); },
                [&](Service &client){ return manager.CreateIfNotExists(&client,aruid,process_id,program_id); });
            if(R_FAILED(create_rc)) {
                BuildCmifReplyResult(create_rc,domain); return true;
            }
            if(!entry) {
                // Already registered: return that genuine resource without reissuing Create.
                if(domain) BuildCmifDomainReply(0,1,&client_resource.object_id,0,nullptr);
                else BuildCmifReply(0,0,nullptr,1,&client_resource.session);
                return true;
            }

            if (domain)
            {
                // The forward is a domain, so the real IAppletResource came back as a domain
                // object: hand the client that very id and host it on our side.
                const u32 object_id = client_resource.object_id;
                if (object_id == 0)
                {
                    serviceClose(&client_resource);
                    BuildCmifReplyResult(MAKERESULT(11, 403), true);
                    return true;
                }

                m_sessions[idx - 2].objects->push_back(DomainObject{object_id, SessionKind::AppletResource, entry});

                const u32 out_objects[1] = {object_id};
                BuildCmifDomainReply(0, 1, out_objects, 0, nullptr);
                return true;
            }

            Session sub = {};
            sub.kind = SessionKind::AppletResource;
            sub.info=m_sessions[idx-2].info;
            sub.forward=client_resource;
            sub.entry = entry;
            return ReplyProxy(sub);
        }

        bool Server::HookGetSharedMemoryHandle(const std::shared_ptr<HidSharedMemoryEntry> &entry, bool domain)
        {
            const Handle copy_handles[1] = {entry->GetSharedMemoryHandle().handle};
            if (domain)
                BuildCmifDomainReply(0, 0, nullptr, 1, copy_handles);
            else
                BuildCmifReply(0, 1, copy_handles, 0, nullptr);
            return true;
        }

        // The CMIF in-data of the request, past the domain header a domain session adds.
        const void *Server::GetInData(const HipcParsedRequest &r, bool domain)
        {
            const CmifInHeader *in = domain
                                         ? reinterpret_cast<const CmifInHeader *>(GetDomainInHeader(r, m_request) + 1)
                                         : GetInHeader(r, m_request);
            return in + 1;
        }

        bool Server::HookMotion(Handle forward, u64 pid, const HipcParsedRequest &r, u32 command, bool domain)
        {
            if (command < 66 || command > 89) return false;
            const void *data = GetInData(r, domain);
            const size_t offset = static_cast<const u8 *>(data) - m_request;
            const size_t raw_end = reinterpret_cast<const u8 *>(r.data.data_words) - m_request + 4*r.meta.num_data_words;
            if (offset > sizeof(m_request) || raw_end < offset || raw_end > sizeof(m_request)) return false;
            // Start the actual device, including handheld Joy-Con, before deciding on fallback.
            ForwardAndReply(r,forward,domain);
            CmifResponse native{};
            const Result native_rc=cmifParseResponse(&native,g_reply,domain,0);
            MotionReply response{};
            auto &manager=HidSharedMemoryManager::GetHidSharedMemoryManager();
            const bool overridden=manager.MotionCommand(pid,command,data,raw_end-offset,native_rc,response);
            if (overridden)
                std::memcpy(BuildCmifDataReply(response.size,domain),response.data,response.size);
            return true;
        }

        bool Server::HookConsoleSensor(Service &forward, u64 pid, const HipcParsedRequest &r,
                                       u32 command, bool domain)
        {
            if (command < 304 || command > 307) return false;
            const void *data=GetInData(r,domain);
            const size_t offset=static_cast<const u8 *>(data)-m_request;
            const size_t raw_end=reinterpret_cast<const u8 *>(r.data.data_words)-m_request+
                                 4*r.meta.num_data_words;
            const bool valid=offset<=sizeof(m_request) && raw_end>=offset && raw_end<=sizeof(m_request);
            const size_t size=valid?raw_end-offset:0;
            u64 aruid=0, size0=0, size1=0;
            if(size>=sizeof(aruid)) std::memcpy(&aruid,data,sizeof(aruid));
            if(command==306 && size>=3*sizeof(u64)) {
                std::memcpy(&size0,static_cast<const u8 *>(data)+sizeof(u64),sizeof(size0));
                std::memcpy(&size1,static_cast<const u8 *>(data)+2*sizeof(u64),sizeof(size1));
            }
            auto &manager=HidSharedMemoryManager::GetHidSharedMemoryManager();
            const auto *domain_header=domain?GetDomainInHeader(r,m_request):nullptr;
            const u16 domain_data_size=static_cast<u16>(sizeof(CmifInHeader)+
                                                        (command==306?3*sizeof(u64):sizeof(u64)));
            const bool no_buffers=r.meta.num_send_statics==0 && r.meta.num_send_buffers==0 &&
                r.meta.num_recv_buffers==0 && r.meta.num_exch_buffers==0 && r.meta.num_recv_statics==0;
            const bool standard=valid && r.meta.send_pid && r.pid==pid && no_buffers &&
                (!domain || (domain_header->num_in_objects==0 && domain_header->data_size==domain_data_size)) &&
                r.meta.num_move_handles==0 &&
                ((command==306 && r.meta.num_copy_handles==2 && size>=3*sizeof(u64) && size<=36 &&
                  size0==0x1000 && size1==0x7f000) ||
                 (command!=306 && r.meta.num_copy_handles==0 && size>=sizeof(u64) && size<=20));
            bool handled=false, probe_candidate=false;
            const bool locked=standard && manager.BeginConsoleCommand(pid,command,aruid,handled,probe_candidate);
            if(handled) {
                for(u32 i=0;i<r.meta.num_copy_handles;i++) svcCloseHandle(r.data.copy_handles[i]);
                for(u32 i=0;i<r.meta.num_move_handles;i++) svcCloseHandle(r.data.move_handles[i]);
                BuildCmifReplyResult(0,domain);
                return true;
            }
            ForwardAndReply(r,forward.session,domain);
            if (locked) {
                CmifResponse response{};
                const Result rc = cmifParseResponse(&response, g_reply, domain, 0);
                manager.EndConsoleCommand(pid, command, aruid, rc, &forward, probe_candidate);
            }
            return true;
        }

        bool Server::ProcessRequest(s32 idx, const HipcParsedRequest &r)
        {
            Session &s = m_sessions[idx - 2];
            const CmifInHeader *in = GetInHeader(r, m_request);
            const u32 command_id = in->command_id;

            if (s.kind == SessionKind::Hid && command_id == 0)
                return HookCreateAppletResource(idx, *reinterpret_cast<const u64 *>(in + 1));
            if (s.kind == SessionKind::AppletResource && command_id == 0)
                return HookGetSharedMemoryHandle(s.entry, false);
            if (s.kind == SessionKind::Hid && HookMotion(s.forward.session, s.info.process_id, r, command_id, false))
                return true;
            if (s.kind == SessionKind::Hid && HookConsoleSensor(s.forward, s.info.process_id, r, command_id, false))
                return true;
            return ForwardAndReply(r, ForwardSessionFor(s), false);
        }

        bool Server::ProcessDomainRequest(s32 idx, const HipcParsedRequest &r)
        {
            Session &s = m_sessions[idx - 2];
            const CmifDomainInHeader *domain_hdr = GetDomainInHeader(r, m_request);
            const u8 domain_type = domain_hdr->type;
            const Handle forward_session = ForwardSessionFor(s);

            if (domain_type == CmifDomainRequestType_Close)
            {
                // Our ids are the real service's ids, so the close has to reach it - and the
                // entry must stop owning an object the client just freed.
                s.CloseObject(domain_hdr->object_id);
                return ForwardAndReply(r, forward_session, true);
            }

            DomainObject *object = FindDomainObject(s, domain_hdr->object_id);
            if (domain_type == CmifDomainRequestType_SendMessage && object != nullptr)
            {
                const auto *in=reinterpret_cast<const CmifInHeader *>(domain_hdr+1);
                const u32 command_id=in->command_id;
                if (object->kind == SessionKind::AppletResource && command_id == 0)
                    return HookGetSharedMemoryHandle(object->entry, true);

                if (object->kind == SessionKind::Hid)
                {
                    if (command_id == 0)
                        return HookCreateAppletResource(idx, *reinterpret_cast<const u64 *>(in+1));
                    if (HookMotion(s.forward.session, s.info.process_id, r, command_id, true))
                        return true;
                    if (HookConsoleSensor(s.forward, s.info.process_id, r, command_id, true))
                        return true;
                }
            }

            return ForwardAndReply(r, forward_session, true);
        }

        bool Server::ProcessSession(s32 idx)
        {
            HipcParsedRequest r = hipcParseRequest(m_request);

            switch (r.meta.type)
            {
                case CmifCommandType_Close:
                case TipcCommandType_Close:
                    CloseSessionAt(idx);
                    return false;

                case CmifCommandType_Request:
                case CmifCommandType_RequestWithContext:
                    if (m_sessions[idx - 2].is_domain)
                        return ProcessDomainRequest(idx, r);
                    return ProcessRequest(idx, r);

                case CmifCommandType_Control:
                case CmifCommandType_ControlWithContext:
                    // Control messages are never domain-wrapped, whatever the session is.
                {
                    const u32 control_id = GetInHeader(r, m_request)->command_id;
                    if (control_id == 0) // ConvertCurrentObjectToDomain
                        return HookConvertToDomain(idx);
                    if(control_id==1 || control_id==2 || control_id==4)
                        return HookClone(idx,r,control_id);
                    return ForwardAndReply(r, ForwardSessionFor(m_sessions[idx - 2]), false);
                }
                default:
                    return ForwardAndReply(r, ForwardSessionFor(m_sessions[idx - 2]), false);
            }
        }

        void Server::Run()
        {
            const SmServiceName hid_name = smEncodeName("hid");

            m_handles.reserve(MaxHandles); m_sessions.reserve(MaxHandles); m_pending_close.reserve(16);
            Result cleanup_rc=0;
            Result rc = gyroInstallMitmReady(&m_port, &m_query, hid_name, &cleanup_rc);
            if (R_FAILED(rc)) return;
            // gyroInstallMitmReady already released SM's implicit future declaration.

            m_handles.clear();
            m_handles.push_back(m_port);
            m_handles.push_back(m_query);

            Handle reply_target = INVALID_HANDLE;
            while (!m_stop)
            {
                s32 idx = 0;
                // Reply and receive are two syscalls, as in libstratosphere: the staged reply
                // is copied into TLS and sent on its own, so the receive below always starts
                // from a buffer we control. A zero timeout returns TimedOut once the reply is
                // delivered.
                if (reply_target != INVALID_HANDLE)
                {
                    std::memcpy(armGetTls(), g_reply, sizeof(g_reply));
                    s32 unused = 0;
                    svcReplyAndReceive(&unused, nullptr, 0, reply_target, 0);
                    reply_target = INVALID_HANDLE;
                }

                for (Handle h : m_pending_close) svcCloseHandle(h);
                m_pending_close.clear();

                // Arm the receive with our pointer buffer, so a request carrying in-pointer
                // data (hid's SetSupportedNpadIdType does) has somewhere to land.
                hipcMakeRequestInline(armGetTls(),
                                      .type = CmifCommandType_Invalid,
                                      .num_recv_statics = HIPC_AUTO_RECV_STATIC, )
                    .recv_list[0] = hipcMakeRecvStatic(g_pointer_buffer, sizeof(g_pointer_buffer));

                rc = svcReplyAndReceive(&idx, m_handles.data(), static_cast<s32>(m_handles.size()), INVALID_HANDLE, UINT64_MAX);

                if (R_FAILED(rc))
                {
                    if (R_VALUE(rc) == KERNELRESULT(ConnectionClosed))
                    {
                        if (idx >= 2 && static_cast<size_t>(idx) < m_handles.size())
                            CloseSessionAt(idx);
                        else
                            break; // port or query closed -> stop
                        continue;
                    }
                    if (R_VALUE(rc) == KERNELRESULT(Cancelled))
                        break;

                    continue;
                }

                if (idx == 0)
                {
                    AcceptNewSession(); // no reply
                }
                else if (idx == 1)
                {
                    SaveRequest();
                    if (ProcessQuery())
                        reply_target = m_query;
                }
                else
                {
                    Handle h = m_handles[idx];
                    SaveRequest();
                    if (ProcessSession(idx))
                        reply_target = h;
                }
            }

            smMitmUninstall(hid_name);
            for (Session &s : m_sessions)
            {
                if (serviceIsActive(&s.forward)) serviceClose(&s.forward);

                svcCloseHandle(s.handle);
            }
            m_sessions.clear();
            for (Handle h : m_pending_close)
                svcCloseHandle(h);
            m_pending_close.clear();
            if (m_query != INVALID_HANDLE)
                svcCloseHandle(m_query);
            if (m_port != INVALID_HANDLE)
                svcCloseHandle(m_port);
            m_handles.clear();
        }

        Server g_server;
        Thread g_thread;
        alignas(0x1000) u8 g_thread_stack[0x4000];
        bool g_initialized = false;

        void ServerThreadFunc(void *)
        {
            g_server.Run();
        }
    } // namespace

    Result Initialize()
    {
        if (g_initialized) return 0;

        Result rc = smMitmInitialize();
        if (R_FAILED(rc)) return rc;

        const Result manager_rc = HidSharedMemoryManager::GetHidSharedMemoryManager().Start();
        if (R_FAILED(manager_rc)) {
            smMitmExit();
            return manager_rc;
        }

        rc = threadCreate(&g_thread, ServerThreadFunc, nullptr, g_thread_stack, sizeof(g_thread_stack), ThreadPriority, ThreadCpuId);
        if (R_FAILED(rc))
        {
            HidSharedMemoryManager::GetHidSharedMemoryManager().Stop();
            smMitmExit();
            return rc;
        }

        rc = threadStart(&g_thread);
        if (R_FAILED(rc))
        {
            threadClose(&g_thread);
            HidSharedMemoryManager::GetHidSharedMemoryManager().Stop();
            smMitmExit();
            return rc;
        }

        g_initialized = true;
        return 0;
    }

    void WaitForExit()
    {
        threadWaitForExit(&g_thread);
    }

    void Finalize()
    {
        if (!g_initialized)
            return;

        g_server.RequestStop();
        svcCancelSynchronization(g_thread.handle);
        threadWaitForExit(&g_thread);
        threadClose(&g_thread);

        HidSharedMemoryManager::GetHidSharedMemoryManager().Stop();
        smMitmExit();

        g_initialized = false;
    }
} // namespace syscon::hid::mitm
