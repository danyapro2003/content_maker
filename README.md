# Content Clipper — Хайлайты и Пересказ V5

На вкладке «Пайплайн» выберите режим «Хайлайты» или «Пересказ». На вкладке «Настройки» доступны общие параметры, ограничения каждого режима и дополнительные настройки обработки. Фоновая музыка включается отдельно для пересказа.

## Готовая сборка для Windows x64

[Скачать ZIP с GitHub Releases](https://github.com/danyapro2003/content_maker/releases/download/v5-tiktok-direct-preview.1/Content-Clipper-Windows-x64.zip) · [Инструкция по подключению TikTok](https://danyapro2003.github.io/content_maker/guide.html)

Распакуйте архив целиком и запустите `content_clipper_highlights_v5.exe`. Библиотеки Qt и плагины включены. Для работы очереди нужен Python 3.9 или новее с командой `python` в PATH. Для монтажа настройте FFmpeg, а для пересказа — также модели распознавания и LLM.

На вкладке «Отложенная загрузка» нажмите «Подключить аккаунт» → TikTok. Понадобится собственное приложение в TikTok for Developers с Login Kit для Desktop и адресом возврата `http://127.0.0.1:48765/callback/`. Введите его Client key и Client secret локально, затем подтвердите доступ к своему профилю в браузере. Для Direct Post можно повторно использовать настройки приложения уже подключённого профиля.

- **Черновик во входящие** использует `video.upload`. В назначенное время программа отправит файл в TikTok. Откройте уведомление и завершите публикацию в TikTok.
- **Direct Post** использует `video.publish`. Включите Direct Post в Content Posting API своего приложения. При планировании проверьте аккаунт и видео, отредактируйте подпись, выберите видимость и подтвердите публикацию. В назначенное время программа отправит ролик и покажет результат обработки. Пока приложение TikTok не прошло аудит, для теста требуется приватный профиль и видимость «Только я». [Правила TikTok](https://developers.tiktok.com/docs/en/content-sharing-guidelines)

Держите Content Clipper открытым в момент отправки. Если компьютер был выключен, очередь обработает просроченные задания при следующем запуске.

## Сборка для Windows

Установите Git, CMake и Qt 6 для **Desktop MinGW 64-bit** вместе с соответствующим компилятором MinGW. В примере используется Qt 6.11.2. Замените пути к Qt и MinGW на свои.

Выполните эти команды в PowerShell.

```powershell
git clone --branch codex/highlights-v5 https://github.com/danyapro2003/content_maker.git
Set-Location content_maker

$qt = 'D:/Qt/6.11.2/mingw_64'
$mingw = 'D:/Qt/Tools/mingw1310_64'
$env:Path = "$mingw/bin;$qt/bin;$env:Path"

cmake -S . -B build/windows -G 'MinGW Makefiles' -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt"
cmake --build build/windows --parallel 4
windeployqt --release --compiler-runtime '.\build\windows\content_clipper_highlights_v5.exe'
```

Запустите `build/windows/content_clipper_highlights_v5.exe`. При переносе сборки скопируйте вместе с EXE DLL и папки плагинов, которые подготовил `windeployqt`, а также папку `scripts`, которую CMake копирует при сборке.

Для обработки видео укажите пути к `ffmpeg.exe` и `ffprobe.exe` в настройках приложения или добавьте их в `PATH`. Python-окружение и модели распознавания для пересказа настраиваются отдельно.

## Полная версия проекта

Тег [legacy-full-v5](https://github.com/danyapro2003/content_maker/tree/legacy-full-v5) сохраняет все прежние режимы и настройки. Полный SHA — 554c3841e8ded168247c676b1e3fad28dbe7ccdc. Ветка полной версии — codex/v5-stable-edit, ветка этой версии — codex/highlights-v5.

Для просмотра файла из архива используйте команду `git show legacy-full-v5:mainwindow.cpp`. Для сравнения версий — `git diff legacy-full-v5..HEAD`.

Настройки этой версии хранятся рядом с EXE в settings-highlights-v5.json. При первом запуске приложение переносит значения из соседнего settings.json. Обе версии используют существующие локальные модели и кэш.
