#!/bin/bash
set -euo pipefail
ulimit -c 0
cd "$(dirname "$0")"
mkdir -p build
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource source/ring.cpp tests/test_hid_contract.cpp -o build/test_hid_contract
./build/test_hid_contract
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource source/motion.cpp tests/test_motion.cpp -o build/test_motion
./build/test_motion
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource tests/test_shared.cpp -o build/test_shared
./build/test_shared
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource source/ring.cpp tests/test_ring.cpp -o build/test_ring
./build/test_ring
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Itests/mock -Isource source/mitm_bootstrap.c tests/test_bootstrap.c -o build/test_bootstrap
./build/test_bootstrap
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource tests/test_owner.cpp -o build/test_owner
./build/test_owner
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource tests/test_sessions.cpp -o build/test_sessions
./build/test_sessions
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Isource tests/test_resource.cpp -o build/test_resource
./build/test_resource
