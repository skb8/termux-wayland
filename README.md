# Termux Wayland

Экспериментальный Wayland-композитор для Termux с выводом и вводом в Android-приложении. Композитор на C использует libwayland и libxkbcommon. APK написан на Java и рисует кадры через Android Canvas.

## Установка

Скачайте `termux-wayland-debug` из [GitHub Actions](https://github.com/skb8/termux-wayland/actions), распакуйте архив и установите APK. Приложению нужен Android 8.0 или новее.

Соберите и установите сервер в Termux.

```sh
pkg install x11-repo
pkg install git clang make pkg-config libwayland libwayland-protocols libxkbcommon
git clone https://github.com/skb8/termux-wayland.git
cd termux-wayland
make
make install PREFIX="$PREFIX"
```

## X11-приложения

Установите Xwayland и нужные приложения. Для рабочего стола Xfce:

```sh
pkg install xwayland xfce4
```

В Termux задайте номер дисплея и запустите сервер в фоне:

```sh
export DISPLAY=:0
termux-wayland :0 &
```

Когда сервер напечатает `DISPLAY=:0`, запускайте любое X11-приложение в этой сессии. Сервер публикует код подключения APK после того, как Xwayland готов. Например:

```sh
startxfce4
```

В новой сессии Termux достаточно снова экспортировать `DISPLAY=:0`. X11-сокет доступен процессам того же UID. Если Xfce пишет `Connection refused` или `Cannot open display`, проверьте X11 отдельно:

```sh
pkg install xorg-xdpyinfo
xdpyinfo -display "$DISPLAY" >/dev/null && startxfce4
```

## Подключение Android-приложения

При обновлении выполните `git pull --ff-only` и `make install PREFIX="$PREFIX"` из каталога репозитория, затем перезапустите сервер и установите APK из свежей сборки. Команда `make` обновляет только `./build/compositor/termux-wayland`. Для проверки его можно запустить напрямую, указав тот же номер X-дисплея.

После запуска сервера откройте **Termux Wayland**. При первом подключении нажмите **Connect** в диалоге подтверждения. Последующие запуски сервера из той же установки Termux подключаются автоматически при открытии APK. Сервер отправляет параметры сессии через адресное сообщение Android. При открытии APK может запросить это сообщение повторно. Кадры и ввод передаются через локальный TCP.

Если автоматическое подключение не сработало, разверните **Connect with a code** и вставьте значение из строки `Connection code`. После переустановки Termux может понадобиться кнопка **Forget Termux pairing**. После сброса запустите сервер заново. Если Termux сообщает, что отсутствуют команды `am` и `termux-am`, установите `pkg install termux-am`.

## Нативные Wayland-клиенты

Запустите `termux-wayland` без номера дисплея, затем откройте APK. В другой сессии Termux укажите каталог и имя сокета. Если задан собственный `XDG_RUNTIME_DIR`, используйте его. Если сервер напечатал имя сокета, отличное от `wayland-0`, подставьте это имя.

```sh
pkg install weston
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-$PREFIX/tmp/termux-wayland}"
export WAYLAND_DISPLAY=wayland-0
weston-simple-shm
```

Для проверки прямых касаний используйте `weston-simple-touch`.

## Управление

- Два компактных ряда внизу содержат Esc, Tab, Ctrl, Alt, стрелки и клавиши навигации. Ctrl и Alt переключаются повторным нажатием.
- Кнопка **⌨** открывает экранную клавиатуру. Аппаратная клавиатура использует раскладку XKB композитора. Экранная клавиатура поддерживает ASCII с раскладкой US.
- В меню **⋮** можно переключить режим ввода, открыть **Desktop scale**, отключить **Show cursor**, скрыть системные панели Android или отключиться. Курсор включён по умолчанию. APK получает его изображение и точку клика от композитора, который поддерживает курсоры Wayland-клиентов и Xwayland. Полупрозрачная панель масштаба в верхней части экрана применяет изменения во время перетаскивания, а APK запоминает выбор. **Touch** передаёт точки касания. В **Trackpad** касание даёт левый клик, касание двумя пальцами даёт правый, два пальца прокручивают, а удержание с движением перетаскивает.

Прототип выводит последний открытый `xdg_toplevel` с `wl_shm`. В режиме X11 Xwayland размещает рабочий стол и его окна внутри одного Wayland-окна. Разрешение рабочего стола следует за доступной областью APK при повороте экрана. Всплывающие окна нативных Wayland-клиентов, буфер обмена с Android, Unicode-ввод с экранной клавиатуры и GPU-буферы пока отсутствуют.

## Сборка и проверка

- APK собирается в GitHub Actions. Локально нужны JDK 17, Gradle 8.11.1 и Android SDK 35. Команда `gradle :app:assembleDebug` сохраняет APK в `app/build/outputs/apk/debug/`.
- Linux-проверка `make test` проверяет кадры, изменение разрешения, изображения курсора, ввод, отказ при неверном коде и повторное подключение. `make test-x11` проверяет запуск Xwayland, подключение по `DISPLAY`, права сокета, а также смену разрешения и заполнение кадра в двух ориентациях. Для неё нужны пакеты `xwayland`, `x11-utils` и `x11-xserver-utils` на Ubuntu.

Режимы ввода и нижняя панель разработаны по мотивам [Termux:X11](https://github.com/termux/termux-x11). Жизненный цикл вывода в [eng](https://github.com/skb8/eng) послужил ориентиром для Android-части.
