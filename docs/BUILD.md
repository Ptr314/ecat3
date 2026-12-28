# Настройка окружения и компиляция приложения

В данный момент программа компилируется под следующие платформы:

* Windows XP+
    * Версия i386 на основе Qt 5.6.3 и mingw 4.9.2.
* Windows 7+
    * Версия i386 на основе Qt 5.15.2 и mingw 8.1.0.
* Windows 10+
    * Версия х86_64. Актуальная версия Qt 6.10.2 для mingw 13.10 и MSVC2022.
* macOS 15 (возможна совместимость с более ранними версиями)
    * Универсальная версия х86_64+arm64. Qt 6.11.3, xcode 16
* Linux Ubuntu 20.04+
    * Версия х86_64. Qt 6.11.3, gcc 9.4.0
* Браузер
    * Версия WebAssembly на основе Emscripten. Qt не используется.

## Варианты сборки

Помимо рендерера можно выбрать фронтенды, проверки и аудиодрайвер.

| Ключ | По умолчанию | Что делает |
|---|---|---|
| `ENABLE_GUI` | `ON` | Оконное приложение. При `OFF` Qt не ищется вовсе, и проект конфигурируется на машине без Qt |
| `ENABLE_HEADLESS` | `OFF` | Вторая цель `eCat3-headless`: консольное приложение из тех же исходников, без Qt. Прогоняет сценарии `.ecat` и снимает экран, но не показывает его. Требует C++17, поэтому киты для XP и Windows 7 его не собирают |
| `ENABLE_SELFTEST` | значение `ENABLE_HEADLESS` при первой конфигурации | Отдельная программа `eCat3-selftest` для проверок ядра. Требует C++17. Можно собрать без GUI, консольного фронтенда и MCP. В поставку не входит |
| `ENABLE_MCP` | `OFF` | Управление эмулятором снаружи по протоколу MCP, см. [MCP.md](MCP.md). Без ключа ни один файл этой возможности не компилируется. В оконном варианте поддерживается только `RENDERER_OPENGL` |
| `USE_SDL_AUDIO` | `OFF` | По умолчанию звук выводит miniaudio. Ключ включает SDL2 для звука в Qt и headless независимо от рендерера. Нужен пакет разработки SDL2 |

В Windows с MinGW тип приложения задаёт `WIN32_EXECUTABLE` каждой цели.
При подключении SDL2 CMake задаёт `SDL2_NO_MWINDOWS`, иначе пакет SDL2
добавляет `-mwindows` даже консольным программам. Библиотека `SDL2main`
нужна только окну Qt с SDL. У headless и selftest своя точка входа `main`.

Консольная сборка, заодно с MCP-сервером:

```
cmake -S src -B build-headless -G Ninja -DCMAKE_BUILD_TYPE=Release       -DENABLE_GUI=OFF -DENABLE_HEADLESS=ON -DENABLE_SELFTEST=ON -DENABLE_MCP=ON
cmake --build build-headless --target eCat3-headless eCat3-selftest
ctest --test-dir build-headless --no-tests=error --output-on-failure
```

CTest запускает общие проверки ядра [eCat3-selftest](../tests/README.md#ecat3-selftest) из `deploy/`.
Машинные сценарии `.ecat` входят в отдельный прогон `tests/run_tests.py`.
Если CMake нашёл Python 3, CTest также запускает статические проверки
`check_deploy` и `check_tables`. При включённом `ENABLE_HEADLESS` добавляется
`check_headless`, который запускает временные сценарии и проверяет файлы,
снимки и результаты командной строки. Для всех четырёх проверок нужны обе
консольные цели. Путь к интерпретатору можно задать при конфигурации
через `-DPython3_EXECUTABLE=<путь>`. Сценарии запускает
`python tests/run_tests.py --exe <путь к eCat3-headless>`.
Для отдельной сборки проверок достаточно `-DENABLE_GUI=OFF -DENABLE_HEADLESS=OFF -DENABLE_SELFTEST=ON`.
В уже настроенном каталоге значение `ENABLE_SELFTEST` сохраняется в кэше CMake.

Скрипты выпуска для современных платформ собирают вместе с оконными
вариантами MCP-вариант и консольный, см. [.build/README.md](../.build/README.md).

Версии х86_64 для Windows 10+ и х86_64+arm64 для macOS используют статическую сборку. Версия для Linux использует динамическую сборку в целях лучшей совместимости с разными дистрибутивами. Компиляция происходит в Ubuntu 20.04. 

### Строгий C++11 для ядра

Цель `check_core_cxx11` доступна в [настольной сборке](../src/CMakeLists.txt)
с GCC или Clang с интерфейсом GCC, в том числе при сборке только окна Qt.
Для настроенного каталога `build-headless` выполните из корня проекта

```
cmake --build build-headless --target check_core_cxx11
```

Цель компилирует файлы из `src/emulator/` по [общему списку](../src/emulator_sources.cmake)
с `-std=c++11 -pedantic-errors` без линковки. Она проверяет только активные ветви
препроцессора в выбранной конфигурации. В обычной консольной сборке это встроенный
Z80 и `std::thread`. Код фронтендов, платформенные модули из `src/platform/`
(включая оба аудиодрайвера) и реализации библиотек из `src/libs/` в проверку не входят.
Цель запускается отдельно от обычной сборки и CTest. Консольные программы сохраняют C++17.

С MinGW 4.9.2 и 8.1.0 отключите консольные цели. Для проверки ветви `QThread`
в [thread_compat.h](../src/emulator/thread_compat.h) выберите в `PATH` компилятор
и Qt одного комплекта. В примере для PowerShell используются MinGW 4.9.2 и Qt 5.6.3.
Для MinGW 8.1.0 укажите отдельный каталог сборки и путь `C:/DEV/Qt/5.15.2/mingw810_32`.

```powershell
cmake -S src -B build-qt492 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/DEV/Qt/5.6.3/mingw492_32 -DRENDERER_QT=ON -DFORCE_QT_THREADING=ON -DENABLE_HEADLESS=OFF -DENABLE_SELFTEST=OFF
cmake --build build-qt492 --target check_core_cxx11 --verbose
```

В `dsk_tools` на ревизии `5b580644` макрос `ENABLE_ENUM_FLAG_OPERATORS(FSCaps)`
разворачивается в определения функций. Точку с запятой после последней функции
в [definitions.h](../src/libs/dsk_tools/src/definitions.h) GCC 4.9.2 и 8.1.0
с `-pedantic-errors` считают лишней. GCC 13.1.0 принимает этот заголовок.
Только для GCC до 9 строгая цель берёт каталоги `include` и `src` из интерфейса
`dsk_tools_core` как системные (`-isystem`). Заголовки проекта остаются под
`-pedantic-errors`. Флаги обычных целей и сам подмодуль не меняются.

Подключайте `dsk_tools/core.h` через каталог библиотеки. Путь
`libs/dsk_tools/src/utils.h` через корень проекта (`-I.../src`) обходит
`-isystem`, если так впервые подключается `definitions.h`. Пример подключения
через публичный заголовок есть в [ScriptLog](../src/emulator/script/script_log.cpp).

## Windows

### MINGW

#### 1. Установить программы
* https://download.qt.io/, скачать online-инсталлятор (возможно, из России понадобится зарубежный VPN) и установить следующие компоненты:
    * Qt [X.X.X]
        * MinGW YY.Y.Y
        * Sources
    * Qt Developer and Designer tools
        * Qt Creator
        * Mingw YY.Y.Y (Версия, соответствующая компилятору библиотеки в предыдущем пункте)
        * Mingw 8.1.0 (Версия для сборки i386 для Windows 7)
        * Mingw 4.9.2 (Версия для сборки i386 для Windows XP)
        * cmake
        * ninja
* Python 3
* SDL
    * Скачать SDL версии 2 с https://www.libsdl.org/ (development version)
    * Распаковать
    * Добавить путь к переменной окружения CMAKE_PREFIX_PATH

#### 2. Настройка IDEs

##### 2.1 Настройка Qt Creator
* Если нужна полная очистка, удалить файлы __CMakeLists.txt.user*__.
* Перейти в настройку для запуска (__Projects/Build & Run/Debug kit/Run__):
    * Установить __Working directory__ как __"репозиторий-приложения\deploy"__.

##### 2.2 Настройка CLion
* Settings / Build, Execution, Deployment / Toolchains:
  * Добавить тулчейны MinGW. Toolset &ndash; директория `C:\DEV\Qt\Tools\mingw1310_64` (пример).
  * Добавить тулчейны MSVC (Тип System). Environment file &ndash; `C:\DEV\MSVC\msvc\setup_x64.bat` (пример).
* Settings / Build, Execution, Deployment / CMake profiles
  * Добавить профиль для каждого тулчейна:
    * CMake options: `-DCMAKE_PREFIX_PATH=C:\DEV\Qt\6.10.2\mingw_64;C:\DEV\SDL2-2.32.10` (пример).
  * Для обновления языковых файлов (в одном из тулчейнов) добавить `-DUPDATE_TRANSLATIONS=ON`.
* Run/Debug configurations
  * Создать конфигурацию для каждого тулчейна:
    * Working directory &ndash; deploy-директория проекта.
    * Environment variables (MinGW): `PATH="C:\\DEV\\Qt\\6.10.2\\mingw_64\\bin;C:\\DEV\\SDL2-2.32.10\\x86_64-w64-mingw32\\bin;%PATH%"` (пример).
    * Environment variables (MSVC): `PATH="C:\\DEV\\Qt\\6.10.2\\msvc2022_64\\bin;C:\\DEV\\SDL2-2.32.10\\msvc2022\\lib\\x64;%PATH%";QT_PLUGIN_PATH=C:\DEV\Qt\6.10.2\msvc2022_64\plugins` (пример).

#### 3. Компиляция статической версии Qt

##### Установка portable-версии MSVC

* Скачать `portable-msvc.py` с [GitHub](https://gist.github.com/mmozeiko/7f3162ec2988e81e56d5c4e22cde9977)

```
python .\portable-msvc.py --msvc-version 14.43 --sdk-version 26100 --accept-license
```
В данном случае будут установлены MSVC2022 17.13 и Windows 11 24H2 SDK. Документацию по скрипту см. на его странице.

##### Компиляция Qt6 (актуальная версия)

https://doc.qt.io/qt-6/windows-building.html

* Отредактировать `.build/vars-mingw-latest.cmd` или `.build/vars-msvc-latest.cmd` на действительные пути.
* Настроить окружение Python 3.
* Открыть командную строку и скомпилировать Qt:

```
cd репозиторий-приложения\.build
%SystemRoot%\system32\cmd.exe /E:ON /V:ON /k vars-msvc-latest.cmd
C:\DEV\venv\Scripts\activate.bat
mkdir C:\Temp\qt-build
cd C:\Temp\qt-build
configure.bat -static -static-runtime -release -optimize-size -ltcg -opensource -confirm-license -nomake examples -nomake tests -submodules qtbase,qtsvg,qttools,qttranslations -skip qtdeclarative,qtshadertools,qtlanguageserver,qtimageformats,qtactiveqt -no-feature-freetype -no-feature-timezone -no-feature-sha3-fast -no-feature-mdiarea -no-feature-calendarwidget -no-feature-datetimeedit -no-feature-colordialog -no-feature-textodfwriter -no-feature-hijricalendar -no-feature-jalalicalendar -no-feature-designer -no-feature-assistant -platform win32-msvc -prefix %_QT_PREFIX_STATIC%
cmake --build . --parallel
cmake --install .
```

Каталог сборки нужен с коротким путем, как `C:\Temp\qt-build`: пути объектных файлов плагина direct2d длинные, и в глубоком каталоге 
они выходят за 260 символов, а `cl` падает с `C1083: Cannot open compiler generated file: ''`.

Ключи после `-submodules` и перед `-platform` уменьшают программу и сокращают сборку. Статический Qt входит в exe со всем, на что 
ссылается сам, даже если эмулятору это не нужно. Замер на MSVC, вариант OpenGL: Qt в exe без этих ключей (Qt 6.11.2) 19,7 МБ, 
с ними (Qt 6.11.3) 11,6 МБ. Весь exe теперь 19,2 МБ, в zip-архиве 9,1.
* `-skip qtdeclarative,qtshadertools,qtlanguageserver,qtimageformats,qtactiveqt`: эти модули `-submodules` подтягивает сам, как 
  необязательные зависимости `qttools` и `qtsvg`. В программу они не входят, а `qtdeclarative` &ndash; один из самых больших модулей Qt. 
  Без них набор со всеми ключами этого списка проходит configure, сборку в 12 потоков и установку за 23 минуты.
* `-no-feature-timezone` убирает часовые пояса по базе IANA, а с ними и их названия на всех языках (данные CLDR, 3,8 МБ в Qt6Core). 
  `QDateTime` в местном времени и UTC работает и без них, `QTimeZone` эмулятор не использует. Отключить одни названия 
  (`-no-feature-timezone_locale`) на Windows нельзя: часовые пояса Windows в Qt 6.11 без них не компилируются.
* `-no-feature-freetype`: на Windows шрифты рисует DirectWrite, FreeType (0,6 МБ) нужен только движку `fontengine=freetype`, который выбирают вручную. 
  Ключ `-no-freetype` в Qt 6.11 молча ничего не делает.
* `-no-feature-sha3-fast`: SHA-3 в компактном варианте, а не в восьми развернутых (0,2 МБ). Хешами Qt пользуется сам, скорость здесь не важна.
* `-no-feature-mdiarea`, `-no-feature-calendarwidget`, `-no-feature-datetimeedit`, `-no-feature-colordialog`, `-no-feature-textodfwriter`, 
  `-no-feature-hijricalendar`, `-no-feature-jalalicalendar`: классы, которых в эмуляторе нет, а в exe они попадали через ссылки внутри Qt 
  (0,4 МБ). Программа, которой понадобится один из них, получит ошибку компиляции, и ключ придется убрать.
* `-no-feature-designer -no-feature-assistant`: эти программы из статического набора не нужны (`uic` входит в qtbase, `lupdate` и `lrelease` 
  собираются отдельно), а с ключами выше они не компилируются: в них `QMdiArea` и `QColorDialog` без проверки. Окно Linguist требует 
  `mdiarea` и Qt Quick, его configure пропускает сам.
* `-optimize-size` компилирует Qt на размер (`/O1`), а `-ltcg` дает компоновщику выбросить неиспользуемое по всей программе. 
  Скорость эмуляции от них не зависит: ядро собирается с обычными ключами проекта. Программа с таким набором компонуется дольше.

Отключить нельзя `graphicsview` (стиль Windows 11 подключает `QGraphicsDropShadowEffect` без проверки) и `dockwidget` (модуль QtUiTools 
из `qttools` подключает `qdockwidget.h` без проверки): сборка Qt падает. Новый ключ проверяется полной сборкой: qtbase с ним может 
собраться, а плагин или `qttools` &ndash; нет.

Набор с этими ключами собирается заново целиком, в чистом каталоге сборки. Плагины, которые входят в программу, выбирает `qt_import_plugins` 
в `src/CMakeLists.txt`: из форматов изображений только GIF (анимация магнитофона), PNG Qt читает сам. Программа, которой понадобится 
другой формат, добавляет его плагин туда.

Модуль `qtsvg` нужен экранной клавиатуре (окно с рисунком клавиатуры машины). Без него программа собирается, но без клавиатуры: CMake пишет `Qt Svg not found: the on-screen keyboard is disabled`, скрипты выпуска повторяют это предупреждением. Набор, собранный раньше без `qtsvg`, придется пересобрать; есть ли модуль в готовом наборе, видно по каталогу `lib\cmake\Qt6Svg` внутри `%_QT_PREFIX_STATIC%`.

Статический набор для MinGW собирается той же командой в окружении `vars-mingw-latest.cmd`, с `-platform win32-g++` вместо `win32-msvc`; устанавливается он в `_QT_PREFIX_STATIC` из этого файла. С MinGW ключ `-ltcg` не проверялся: если компоновка программы с ним не идет, набор собирается без него.

##### Qt5 для Windows 7

Для Windows 7 необходима версия Qt 5.15 и mingw 8.1.0 (https://download.qt.io/archive/qt/5.15/5.15.16/single/)

~~~
cd репозиторий-приложения\.build
%SystemRoot%\system32\cmd.exe /E:ON /V:ON /k vars-mingw-qt5.15.cmd
cd C:\Temp
mkdir qt5.15-build
cd qt5.15-build
configure.bat -release -nomake examples -nomake tests -opensource -confirm-license -no-opengl -skip qtlocation -skip qtdeclarative -prefix %_QT_PREFIX%
mingw32-make
mingw32-make install
~~~

Примечания: 
* `-no-opengl` используется для исключения установки OpenGL SDK.
* `-skip qtdeclarative` позволяет избежать необходимости в установке Python, но отключает модули QtQuick, QtQml и некоторые другие.
* `-skip qtlocation` исключает непонятную ошибку компиляции в этом модуле
* `qtsvg` собирается по умолчанию: он нужен экранной клавиатуре, и скрипт выпуска кладет `Qt5Svg.dll` рядом с программой.

##### Qt5 для Windows XP

Для XP необходима версия Qt 5.6.3 (https://download.qt.io/new_archive/qt/5.6/5.6.3/single/) и mingw 4.9.2 (https://wiki.qt.io/MinGW)

```
cd репозиторий-приложения\.build
%SystemRoot%\system32\cmd.exe /E:ON /V:ON /k vars-mingw-qt5.6.cmd
mkdir C:\Temp\qt5.6-build
cd C:\Tempqt5.6-build
configure.bat -release -nomake examples -nomake tests -opensource -confirm-license -no-opengl -target xp -no-directwrite -no-compile-examples -skip qtwebengine -skip qtwebview -skip qtandroidextras -skip qt3d -skip qtcanvas3d  -skip qtlocation -skip qtscript -skip qtsensors -skip qtserialbus -skip qtwayland -skip qtdeclarative -prefix %_QT_PREFIX%
mingw32-make
mingw32-make install
```

`qtsvg` собирается по умолчанию: он нужен экранной клавиатуре, и скрипт выпуска кладет `Qt5Svg.dll` рядом с программой. Вызова `QSvgRenderer::transformForElement` в Qt 5.6 еще нет, клавиатура берет вместо него `matrixForElement` с той же цепочкой преобразований родителей.

#### 4. Обновление языковых файлов

__Вариант 1__ (предпочтительный): выполнить предварительную компиляцию с флагом cmake `-DUPDATE_TRANSLATIONS=ON`, после чего обновленные языковые файлы отредактировать утилитой Qt Linguist. Далее откомпилировать итоговый вариант. 

__Вариант 2__: выполнить bat-файл:
~~~
cd .build
update_translations.bat
~~~

* Build-директория, установленная в конфигурации проекта, передаётся аргументом: `update_translations.bat build\Desktop_Qt_6_11_2_MinGW_64_bit-Debug`. Без аргумента используется значение по умолчанию, заданное в bat-файле.
* Команду надо выполнять на той же платформе, где происходил препроцессинг CMakeLists.txt.
* Далее файлы .ts редактируются с помощью Linguist из Qt Creator.

Переводы самого Qt (`qtbase_xx.qm`: кнопки стандартных диалогов, меню полей ввода) встраиваются в программу из каталога `translations` комплекта Qt. Если там нужного языка нет, берется копия из `src/translations/qt`. Так в Qt 5.6 нет `qtbase_bg.qm`, и туда положен файл из Qt 5.15.2 (он же в 6.11.2). Qt 5.6 его загружает.

Новый язык интерфейса &ndash; это файл `.ts` в списках `TS_FILES` и `SUPPORTED_LANGUAGES` (`src/CMakeLists.txt`), флаг в `resources.qrc` и пункт в `MainWindow::add_languages()`; если в комплекте Qt нет `qtbase_xx.qm` этого языка, его копия кладется в `src/translations/qt`. Файлы `.qm` создаются при сборке и в git не входят. Веб-версия переводится отдельно, своими таблицами в `src/wasm/ecat_wasm.js` (см. `docs/dev/frontends.md`).

#### 5. Сборка release-версии для Windows
* Обновить версию приложения в CMakeLists.txt, пересканировать проект (Rescan project), чтобы версия прописалась в заголовочные файлы.
* Закоммитить изменения.
* Откомпилировать приложение нужной версией Qt.
    * актуализировать значения переменных в `.build/vars-mingw-*.cmd`, `.build/vars-msvc-*.cmd`. 
    * Windows XP: `./.build/build-win-i386.bat`.
    * Windows 7: `./.build/build-win-7.bat`.
    * Windows 10+: `./.build/build-win-mingw-latest.bat` или `./.build/build-win-msvc-latest.bat`.

  Каждый скрипт собирает свои рендереры и упаковывает по zip-архиву на рендерер в `.build/release/`. Аргумент `clean` (например `build-win-msvc-latest.bat clean`) предварительно удаляет build-директории, аргумент `all` добавляет варианты на рендерере Qt, которые по умолчанию не собираются.

---
## macOS

https://doc.qt.io/qt-6/macos.html

Далее описывается установка окружения из offline-инсталляторов, так как сетевая установка под виртуальными машинами работала нестабильно.

### 1. Установить xcode

Дистрибутив взять здесь: https://xcodereleases.com, нужен аккаунт на Apple Developer.

* Скопировать файл `.xip` в папку `/Applications` и там распаковать. Файл `.xip` удалить
* Выполнить команду `sudo xcode-select --switch /Applications/Xcode.app`
* Закомментировать `helper = osxkeychain` в файле `/Applications/Xcode.app/Contents/Developer/usr/share/git-core/gitconfig`, чтобы отключить хранение паролей Git в локальной системе.

### 2. Установить HomeBrew

https://brew.sh/

Для виртуальных машин с процессором Intel:

```
/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/df3c25561/install.sh)"`
```

### 3. Установить утилиты

cmake, ninja, принять лицензию xcode:

```
brew install cmake
brew install ninja
sudo xcodebuild -license
```

### 4. Установить Qt

Если нужна только компиляция, то Qt Creator можно не устанавливать.

С https://download.qt.io/official_releases/qtcreator/latest/ скачать Qt Creator Offline Installer и с https://download.qt.io/official_releases/qt/ Qt Sources (qt-everywhere-src-X.X.X.tar.xz)
* Установить Qt Creator обычным образом (открыть файл `.dmg`, перетащить иконку в `/Applications`).
* qt-everywhere-src-X.X.X.tar.xz поместить в ~/Downloads

### 5. Собрать статическую версию Qt

Для сборки универсальной статической версии Qt x86_64+arm64 используйте скрипт `.build/macos_build_qt_universal.sh`. Данный скрипт исходит из следующих условий:
* Архив с исходными файлами лежит в `~/Downloads/`.
* Распаковка происходит в `/tmp`.
* Установка происходит в `~/Qt-$QT_VERSION-static-universal`.
* После установки можно отдельно скопировать Qt в `/usr/local` и установить системные пути при необходимости.
* Скрипт собирает те же модули с теми же ключами, что и статический набор для Windows (см. [Компиляция Qt6](#компиляция-qt6-актуальная-версия)),
  кроме `-no-feature-mdiarea`: `qtbase`, `qtsvg` для экранной клавиатуры, `qttools` (`lupdate` и `lrelease` для переводов) и `qttranslations`.
  Qt собирается на размер, без часовых поясов, FreeType и классов, которыми эмулятор не пользуется. На macOS шрифты рисует
  CoreText, и FreeType там нужен тоже только движку, который выбирают вручную.
* Перед configure скрипт удаляет каталог сборки, а перед установкой &ndash; каталог установки: configure поверх прежнего оставляет
  признаки из его `CMakeCache.txt`, а в прежней установке остаются модули и плагины, и статическая программа подхватит их плагины.
  Включить признак в готовом каталоге (`cmake -DFEATURE_mdiarea=ON .`) тоже нельзя: файлы признака компилируются, но moc для них
  не запускается, и сборка падает на `moc_qmdiarea.cpp file not found`.

Перед запуском нужно актуализировать пути в первых строках файла. Qt 6.11 собирается Xcode 15 и новее (SDK macOS 14),
программа с ним работает на macOS 13 и новее; нужны CMake 3.25+ и Ninja.

`QMdiArea` остается в наборе: стиль `macos` обращается к `QMdiSubWindow` без проверки (`qmacstyle_mac.mm` в Qt 6.11.3), и с
`-no-feature-mdiarea` сборка Qt падает. Других обращений к отключенным классам в коде Qt для macOS (плагин `cocoa`, стиль `macos`,
ядро) по исходникам 6.11.3 нет, но до конца набор с этими ключами на macOS еще не собирался. Если сборка упадет на другом
классе, ключ этого класса надо убрать из `configure_universal`. `-ltcg` вынесен в переменную `QT_LTCG` в начале скрипта: если
программа с набором не компонуется, переменную надо очистить и собрать набор заново.

После перезагрузки системы `/tmp` очищается, поэтому для повторного запуска надо распаковывать исходники заново.

### 6. Добавить Kit в Qt Creator 

Из папки `~/Qt-$QT_VERSION-static-universal` или `/usr/local/Qt-X.X.X-static` (включить отображение скрытых папок при необходимости).

### 7. Установка SDL2

https://www.csalmeida.com/log/how-to-install-sdl2-on-macos/

* Скачать SDL2-X.X.X.dmg по адресу https://github.com/libsdl-org/SDL/releases
* Скачать SDL2_image-Y.Y.Y.dmg https://github.com/libsdl-org/SDL_image/releases
* Поочередно открыть оба архива и перетащить парку Framework в `/Library/Frameworks`.
* После первого запуска приложения перейти в системные настройки и в разделе безопасности разрешить работу библиотеки.

### 8. Сборка приложения

Для сборки приложения используется скрипт `.build/build-macos.sh`. Перед первым запуском необходимо актуализировать следующе переменные: QT_PATH.

На выходе должен быть получен файл `.dmg`.

---
## Ubuntu 20.04

В целях совместимости, для сборки выбирается самая старая версия из текущих на поддержке, на 12.2024 это Ubuntu 20.04. В более новых версиях не запустится linuxdeployqt.

#### 1. Установить программы
* https://download.qt.io/, скачать online-инсталлятор (возможно, из России понадобится зарубежный VPN) и установить следующие компоненты:
    * Qt Developer and Designer tools
        * Qt Creator
        * cmake
        * ninja
* Компилятор `sudo apt install g++`
* SDL2 `sudo apt install libsdl2-dev`
* Скачать linuxdeployqt: https://github.com/probonopd/linuxdeployqt/releases и разместить в `~/Downloads`.
* Архив исходников Qt `qt-everywhere-src-X.X.X.tar.xz` (https://download.qt.io/official_releases/qt/) поместить в `~/Downloads`.

Сам Qt из online-инсталлятора не ставится: Qt 6.11 оттуда в Ubuntu 20.04 не запустится, его библиотеки требуют glibc 2.34,
а в этой версии 2.31. Qt собирается из исходников, см. п. 2.

Добавить в `~/.profile` пути к cmake и ninja:
```
PATH="~/Qt/Tools/Cmake/bin:~/Qt/Tools/Ninja:${PATH}"
```

Если cmake выводит ошибку вида `Qt6Gui could not be found because dependency WrapOpenGL could not be found.`, поставить библиотеку:

```
sudo apt install libgl1-mesa-dev
```

#### 2. Собрать Qt

Для сборки Qt используется скрипт `.build/linux_build_qt.sh`. Данный скрипт исходит из следующих условий:
* Архив с исходными файлами лежит в `~/Downloads/`.
* Распаковка происходит в `~/dev`, сборка &ndash; в `~/dev/qt-build-linux`.
* Установка происходит в `~/Qt-$QT_VERSION-shared`, оттуда Qt берет `build-linux.sh` (`QT_PATH`).
* `bash linux_build_qt.sh` делает все три шага подряд, по одному их запускают аргументами `extract`, `configure` и `build`.
* Перед configure скрипт удаляет каталог сборки, а перед установкой &ndash; каталог установки: configure поверх прежнего оставляет
  признаки из его `CMakeCache.txt`, а плагины прежней установки linuxdeployqt положил бы в AppImage.

Перед запуском нужно актуализировать пути в первых строках файла. Нужны CMake 3.22+ (в apt Ubuntu 20.04 версия 3.16, поэтому
cmake из инсталлятора, см. п. 1), Ninja, Python 3 и пакеты для окна X11, шрифтов и OpenGL:

```
sudo apt install python3 libgl1-mesa-dev libdbus-1-dev libatspi2.0-dev \
    libfontconfig1-dev libfreetype-dev libx11-dev libx11-xcb-dev libxcb-cursor-dev \
    libxcb-glx0-dev libxcb-icccm4-dev libxcb-image0-dev libxcb-keysyms1-dev \
    libxcb-randr0-dev libxcb-render-util0-dev libxcb-shape0-dev libxcb-shm0-dev \
    libxcb-sync-dev libxcb-util-dev libxcb-xfixes0-dev libxcb-xkb-dev libxcb1-dev \
    libxext-dev libxfixes-dev libxi-dev libxkbcommon-dev libxkbcommon-x11-dev libxrender-dev
```

Набор динамический, как и раньше: AppImage везет библиотеки Qt с собой. Модули и ключи те же, что у статического набора для Windows
(см. [Компиляция Qt6](#компиляция-qt6-актуальная-версия)), с такими отличиями:
* FreeType остается: в Linux он вместе с Fontconfig и рисует шрифты.
* `-no-icu`: ICU нет и в Qt для Windows и macOS, а здесь linuxdeployqt положил бы его библиотеки в AppImage (из них 30 МБ занимает
  `libicudata`). Без ICU в Qt остаются кодировки UTF-8/16/32 и Latin-1, а сравнение строк по правилам языка берется у системы;
  эмулятор не делает через Qt ни того, ни другого.
* `-no-libjpeg -no-ico`: из форматов изображений qtbase остается только GIF, как у статического набора по `qt_import_plugins`.
  Динамический Qt загружает плагины при запуске, и linuxdeployqt кладет в AppImage все форматы набора.
* `-xcb -fontconfig -opengl desktop` останавливают configure, если какого-то пакета из списка нет. Иначе набор соберется
  без окна X11, без шрифтов системы или без OpenGL, и это выяснится только при запуске AppImage.

Ключи взяты из сборки для Windows, на Linux они сборкой еще не проверены. Код Qt для Linux (плагин `xcb`, темы, методы ввода)
по исходникам 6.11.3 к отключенным классам не обращается, `mdiarea` здесь, в отличие от macOS, отключается. Если сборка Qt все же
упадет на отключенном классе (как стиль Windows 11 на `graphicsview`), ключ этого класса надо убрать из `configure_qt`. `-ltcg` вынесен в переменную `QT_LTCG` в начале
скрипта: если набор не собирается или программа с ним не компонуется, переменную надо очистить и собрать набор заново.

#### 3. Настроить Kit в Qt Creator
* Kit на Qt из `~/Qt-$QT_VERSION-shared`.
* Если нужна полная очистка, удалить файлы __CMakeLists.txt.user*__.

#### 4. Сборка приложения

Для сборки приложения используется скрипт `.build/build-linux.sh`. Перед первым запуском необходимо актуализировать следующе переменные: QT_PATH и LINUXDEPLOYQT.

cmake и ninja должны быть в PATH (см. п. 1).

На выходе должен быть получен файл `.AppImage`.


---
## WebAssembly (браузер)

Сборка для браузера не использует Qt: в неё идёт только Qt-независимое
ядро эмулятора (`src/emulator/`) плюс страница и склейка из `src/wasm/`.
Поэтому и цепочка тут своя — Emscripten, — и результат не выпуск, а **пакет
для выкладки**: каталог со статикой, который кладётся в корень сайта как
есть.

### 1. Установить Emscripten

```
git clone https://github.com/emscripten-core/emsdk.git C:\DEV\emsdk
cd C:\DEV\emsdk
emsdk install latest
emsdk activate latest
```

Свой Python и node emsdk ставит сам, отдельно их не нужно. CMake и Ninja
берутся из поставки Qt, как и в остальных скриптах.

Путь к emsdk прописан в `.build/vars-emsdk.cmd` — если каталог другой,
править надо только там. Под Unix достаточно `source emsdk_env.sh` перед
запуском.

### 2. Сборка

```
cd .build
build-wasm.cmd          # под Unix: ./build-wasm.sh
```

Аргумент `clean` предварительно удаляет build-директорию.

На выходе — `.build/release/ecat-<версия>-web/` и тот же каталог в zip
рядом. Конфигурации машин, ПЗУ и образы дисков из `deploy/` упаковываются
в отдельный `.bundle` на каждую машину (`src/wasm/package_machines.py`), и
страница тянет только тот, который выбрали. Чтобы добавить машину, править
страницу или скрипт сборки не нужно — достаточно положить `.cfg` в
`deploy/computers/`.

### 3. Выкладка

Эмулятор собран с потоками (`-pthread`), а`SharedArrayBuffer` доступен 
только на изолированном происхождении, поэтому обязательна установка следующих заголовков:

```
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

Готовый пример настройки nginx с пояснениями лежит в самом пакете
(`nginx.conf.example`), исходники — в `.build/web/`.

Для пробы на своей машине:

```
python src/wasm/serve_wasm.py .build/release/ecat-<версия>-web 8080 --open
```

Под Windows то же делает `.build/serve-wasm.cmd` (с аргументом `build` —
предварительно пересобрав пакет), см. `.build/README.md`. Обычный
`python -m http.server` не годится: он этих заголовков не ставит.


# Полезные ссылки

* Online assembler: https://www.asm80.com/onepage/asm8080.html
* Online disassembler: https://86rk.ru/disassm/
