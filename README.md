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

Запустите сервер с номером дисплея и оставьте его работать в первой сессии Termux.

```sh
pkg install xwayland
termux-wayland :1
```

Скопируйте код из строки `Connection code`, вставьте его в Android-приложение и нажмите **Connect**. Когда Xwayland готов, сервер напечатает `DISPLAY` и `XAUTHORITY`. Во второй сессии Termux экспортируйте оба напечатанных значения. В команде ниже замените пример пути на тот, который выдал сервер.

```sh
export DISPLAY=:1
export XAUTHORITY='/путь/из/строки/XAUTHORITY'
```

Теперь можно запускать X11-приложения из этой сессии, например:

```sh
pkg install xterm
xterm
```

Рабочий стол тоже запускается из этой сессии обычной командой. Для Xfce подойдут `pkg install xfce4 dbus` и `dbus-run-session -- xfce4-session`. При перезапуске сервера экспортируйте новый путь `XAUTHORITY`.

## Нативные Wayland-клиенты

Запустите `termux-wayland` без номера дисплея, затем подключите APK по коду. В другой сессии Termux укажите каталог и имя сокета. Если задан собственный `XDG_RUNTIME_DIR`, используйте его. Если сервер напечатал имя сокета, отличное от `wayland-0`, подставьте это имя.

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
- В меню **⋮** можно переключить режим ввода, скрыть системные панели Android или отключиться. **Touch** передаёт точки касания. В **Trackpad** касание даёт левый клик, касание двумя пальцами даёт правый, два пальца прокручивают, а удержание с движением перетаскивает.

Прототип выводит последний открытый `xdg_toplevel` с `wl_shm`. В режиме X11 Xwayland размещает рабочий стол и его окна внутри одного Wayland-окна размером 960×540. APK вписывает его в экран при повороте. Всплывающие окна нативных Wayland-клиентов, буфер обмена с Android, Unicode-ввод с экранной клавиатуры и GPU-буферы пока отсутствуют.

## Сборка и проверка

- APK собирается в GitHub Actions. Локально нужны JDK 17, Gradle 8.11.1 и Android SDK 35. Команда `gradle :app:assembleDebug` сохраняет APK в `app/build/outputs/apk/debug/`.
- Linux-проверка `make test` проверяет кадры, изменение разрешения, ввод, отказ при неверном коде и повторное подключение. `make test-x11` проверяет запуск Xwayland, авторизацию X11-клиентов и вывод X11-кадра. Для неё нужны пакеты `xwayland`, `x11-utils` и `x11-xserver-utils` на Ubuntu.

Режимы ввода и нижняя панель разработаны по мотивам [Termux:X11](https://github.com/termux/termux-x11). Жизненный цикл вывода в [eng](https://github.com/skb8/eng) послужил ориентиром для Android-части.
