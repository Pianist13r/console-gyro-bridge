# Console Gyro Bridge 0.6.10

[English](#english) · [Русский](#русский)

[Download ZIP / Скачать ZIP](https://github.com/Pianist13r/console-gyro-bridge/releases/latest) · [Telegram channel / Канал](https://t.me/ConsoleGyroBridge) · [ZIP on Telegram / ZIP в Telegram](https://t.me/ConsoleGyroBridge/3) · [Support on DonationAlerts / Поддержать разработку](https://www.donationalerts.com/r/pianist13r)

## English

Use the Nintendo Switch console’s own gyroscope for motion controls in handheld mode. In *The Legend of Zelda: Breath of the Wild*, for example, tilting the console lets you aim your bow even when your controllers have no motion sensors. The module works with controllers of any brand that the system recognizes as **Handheld**. It requires Atmosphère and a game that supports handheld motion controls. If the controller already provides motion data, the game keeps using it. Buttons and sticks work as usual.

In 0.6.10 the module skips repeated gyro resets and empty input buffers while the game is using buttons alone. Buttons and sticks keep their usual update rate.

### Install or update

1. Download `Console-Gyro-Bridge-0.6.10-r2.zip` from the links above and extract it. The ZIP includes the offline guide `INSTALL — УСТАНОВКА.html`.
2. Open your SD card on a computer. Power off the Switch before removing the card, or use **Tools → USB Tools → SD Card** in Hekate. For an update, back up `atmosphere/contents/4200000000475952` to your computer.
3. Copy the archive’s `atmosphere` folder to the root of the SD card and choose **merge folders**. If your file manager only offers to replace the entire folder, copy the two files listed below individually. An empty `boot2.flag` is correct.
4. If you previously created `config/console-gyro-bridge/disabled`, remove it to enable the module. Safely eject the card, fully reboot into Atmosphère and enable motion controls in the game.

To check a game transition, aim the bow in Zelda, close the game from HOME and open another game with motion controls. Reopen Zelda and check that tilting the console still moves the bow after a minute. To disable the module, remove **only** its `flags/boot2.flag` listed below and reboot. To restore a previous version, copy back the module folder you saved.

## Русский

Гироскоп самой Nintendo Switch позволяет управлять движением в портативном режиме. Например, в *The Legend of Zelda: Breath of the Wild* можно целиться из лука, наклоняя консоль, даже с контроллерами без датчиков движения. Подходят контроллеры любой марки, которые система распознаёт в режиме **Handheld**. Нужны Atmosphère и игра с поддержкой управления движением в портативном режиме. Если контроллер уже передаёт свои показания, игра продолжит их получать. Кнопки и стики работают как обычно.

В версии 0.6.10, пока игра использует только обычный ввод, модуль пропускает повторные сбросы гироскопа и уже пустые буферы. Частота обновления кнопок и стиков сохраняется.

### Установка и обновление

1. Скачайте `Console-Gyro-Bridge-0.6.10-r2.zip` по ссылкам вверху и распакуйте. Внутри есть офлайн-инструкция `INSTALL — УСТАНОВКА.html`.
2. Откройте SD-карту на компьютере. Для картридера полностью выключите консоль. В Hekate выберите **Tools → USB Tools → SD Card**. При обновлении сохраните на компьютере копию каталога `atmosphere/contents/4200000000475952`.
3. Скопируйте из архива папку `atmosphere` в корень SD и выберите **объединение папок**. Если программа предлагает только замену папки целиком, перенесите два файла из списка ниже по отдельности. Файл `boot2.flag` должен быть пустым.
4. Если раньше создавали файл `config/console-gyro-bridge/disabled`, удалите его для включения модуля. Безопасно извлеките карту, полностью перезагрузите консоль в Atmosphère и включите управление движением в игре.

Для проверки перехода прицельтесь из лука в Zelda, закройте игру через HOME и запустите другую игру с управлением движением. Вернитесь в Zelda и через минуту проверьте, откликается ли прицел на наклон. Чтобы отключить модуль, удалите **только** его `flags/boot2.flag` из списка ниже и перезагрузите консоль. Чтобы вернуть предыдущую версию, восстановите сохранённую папку модуля.

## SD files / Файлы на SD

```text
atmosphere/contents/4200000000475952/exefs.nsp
atmosphere/contents/4200000000475952/flags/boot2.flag
```

## Build and test / Сборка и проверка

In Bash, set `DEVKITPRO` to your SDK directory and run `bash build.sh` from the source root. The build produces `build/exefs.nsp`. On Linux or WSL, `bash test.sh` runs the ASan/UBSan tests. The ARM64 tests below require a built module, Python, Unicorn and pyelftools. Keep `DEVKITPRO` set when running them.

В Bash задайте `DEVKITPRO` как путь к SDK и запустите `bash build.sh` из корня исходников. Сборка создаст `build/exefs.nsp`. В Linux или WSL команда `bash test.sh` запускает проверки с ASan/UBSan. Для проверок ARM64 ниже нужны собранный модуль, Python, Unicorn и pyelftools. Оставьте переменную `DEVKITPRO` заданной.

Tested toolchain / Проверенные инструменты: devkitA64 r29.2, libnx 4.12.0, switch-tools 1.13.1.

```sh
python tests/test_handheld_elf.py
python tests/test_probe_handoff.py
python tests/test_botw_last_session.py
python tests/test_idle_input.py
python tests/test_sensor_routes.py
python tests/test_sensor_yield_failures.py
```

## License / Лицензия

The project and its sys-con derivatives are distributed under GNU GPLv3. Исходники проекта и производные части sys-con распространяются под GNU GPLv3. [License / Лицензия](LICENSE) · [Third-party notices / Сторонние компоненты](UPSTREAM.md)
