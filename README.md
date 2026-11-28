# Termux Wayland

Экспериментальный Wayland-композитор для Termux и Android-приложение для вывода и ввода. Композитор на C использует libwayland и libxkbcommon. Интерфейс APK написан на Java и рисует кадры через Android Canvas.

## Запуск на телефоне

Скачайте `termux-wayland-debug` из [GitHub Actions](https://github.com/skb8/termux-wayland/actions), распакуйте архив и установите APK. Приложению нужен Android 8.0 или новее.

В Termux соберите композитор и запустите его в первой сессии:

```sh
pkg install x11-repo
pkg install git clang make pkg-config libwayland libwayland-protocols libxkbcommon weston
git clone https://github.com/skb8/termux-wayland.git
cd termux-wayland
make
export XDG_RUNTIME_DIR="$PREFIX/tmp/termux-wayland"
install -d -m 700 "$XDG_RUNTIME_DIR"
./build/compositor/termux-wayland
```

Скопируйте код `порт:ключ` из строки `Connection code`, вставьте его в приложение и нажмите **Connect**. Композитор принимает одно Android-подключение на `127.0.0.1`. Код действует до перезапуска композитора.

Во второй сессии Termux запустите Wayland-клиент. Используйте имя сокета из строки `WAYLAND_DISPLAY`, если оно отличается от примера.

```sh
export XDG_RUNTIME_DIR="$PREFIX/tmp/termux-wayland"
export WAYLAND_DISPLAY=wayland-0
weston-simple-shm
```

Закройте `weston-simple-shm` сочетанием Ctrl+C в Termux и запустите `weston-simple-touch`, чтобы проверить прямые касания.

## Управление

- **Touch** передаёт клиенту точки касания. Для приложений, где требуется мышь, переключитесь на **Trackpad**.
- В режиме **Trackpad** касание даёт левый клик, касание двумя пальцами даёт правый, два пальца прокручивают, а удержание с движением перетаскивает.
- **Keyboard** открывает экранную клавиатуру. Нижняя панель содержит Esc, Tab, Ctrl, Alt и стрелки. Ctrl и Alt переключаются повторным нажатием.
- Аппаратная клавиатура передаёт evdev-коды и использует раскладку XKB композитора. Экранная клавиатура поддерживает ASCII с раскладкой US.
- **Fullscreen** скрывает системные панели Android. Размер вывода обновляется при повороте и изменении размера окна.

Прототип выводит последний открытый `xdg_toplevel` с `wl_shm`. В нём используются программная отрисовка и перенос RGBA-кадров через loopback TCP. Всплывающие окна, буфер обмена, Unicode-ввод с экранной клавиатуры и GPU-буферы пока отсутствуют.

## Сборка и проверка

- APK собирается в GitHub Actions. Локально нужны JDK 17, Gradle 8.11.1 и Android SDK 35. Команда `gradle :app:assembleDebug` сохраняет APK в `app/build/outputs/apk/debug/`.
- Linux-проверка `make test` запускает композитор и тестовый Wayland-клиент. Она проверяет кадры, изменение размера вывода, события указателя, тача и клавиатуры, отказ при неверном коде и повторное подключение.

Режимы ввода и панель клавиш разработаны по мотивам [Termux:X11](https://github.com/termux/termux-x11). Жизненный цикл вывода в [eng](https://github.com/skb8/eng) послужил ориентиром для Android-части.
