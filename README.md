# Closet Music — музыка из соседней комнаты

[![Release](https://img.shields.io/github/v/release/Cagema/closet-music)](https://github.com/Cagema/closet-music/releases/latest)
[![CI](https://github.com/Cagema/closet-music/actions/workflows/ci.yml/badge.svg)](https://github.com/Cagema/closet-music/actions/workflows/ci.yml)

Приложение для Windows, которое делает звук приглушённым — как будто вечеринка
происходит в соседнем зале, а ты сидишь в туалете, на кухне или за стеной.

Это не эквалайзер: моделируется физика прохождения звука сквозь стену и дверь
(потеря верхов, резонанс стены, тихая утечка через щель), реверб помещения,
в котором ты находишься, и схлопывание стереокартинки.

<p align="center">
  <img src="docs/native_ui.png" alt="Closet Music — нативный интерфейс" width="820">
</p>

<p align="center">
  <img src="docs/spectrum.png" alt="Спектр до и после" width="820">
</p>

## Скачать

Последний релиз — [Releases](https://github.com/Cagema/closet-music/releases/latest).

**Один файл — `ClosetMusic.exe`.** Скачал, запустил, пользуешься: ничего не
устанавливается, следов в системе не остаётся. Python и .NET не нужны.

**Вариант с установщиком — `ClosetMusicSetup.exe`.** Ставит приложение в профиль
пользователя (`%LOCALAPPDATA%\Programs\Closet Music`) **без прав администратора**.
Ярлык в меню «Пуск», удаление через «Приложения»; обновления тоже идут без UAC.

Windows может показать «Система защитила ваш компьютер» — сборка без цифровой подписи:
«Подробнее» → «Выполнить в любом случае».

## Обновления

Приложение само проверяет новые релизы на GitHub. Если версия новее — внизу окна
появляется «Обновить до X.Y.Z»: скачивает новый exe, проверяет контрольную сумму,
подменяет себя и перезапускается. То же из консоли:

```powershell
ClosetMusic.exe --self-update      # проверить и обновиться
ClosetMusic.exe --version          # текущая версия
```

Установка не нужна: нативная версия — один exe без Python, .NET и внешних DLL.

## Что умеет

**Один режим — без драйверов и дополнительных выходов.** Приложение
перехватывает звук выбранного приложения через WASAPI Process Loopback,
приглушает его сессию до 0.5% (−46 дБ) и компенсирует уровень перед DSP.
В колонках слышен только обработанный звук; виртуальный кабель, HDMI-выход
и перенастройка Windows не нужны.

Выбираешь плеер в списке, пресет, уровень — и нажимаешь «▶ Включить».
При остановке исходная громкость возвращается.

## Пресеты

| Пресет | Ощущение |
|---|---|
| `bathroom` | туалет на вечеринке: кафель, дверь закрыта |
| `kitchen` | кухня: ближе к залу, больше середины |
| `hallway` | коридор: гулко, дверь приоткрыта |
| `neighbor_wall` | сосед за стеной: максимальная изоляция |
| `club_toilet` | клуб: кафель и «жестяной» призвук |

## Сборка из исходников

Нужны Python 3.10+ и Windows 10/11 x64.

```powershell
git clone https://github.com/Cagema/closet-music.git
cd closet-music

python -m venv .venv
.venv\Scripts\python.exe -m pip install pyaudiowpatch pycaw psutil comtypes pyinstaller pillow

# запуск без сборки
.venv\Scripts\python.exe app\closet_gui.py

# сборка exe + zip
build.cmd
```

Сборка релиза автоматическая: пуш тега `v*` запускает GitHub Actions, который
собирает `ClosetMusic-win64.zip` и создаёт релиз.

## Нативная C++ версия

```powershell
build_native.cmd
```

Результат — `dist_native\ClosetMusic.exe`, около **0.5 МБ**. Внутри нет Python,
.NET и внешних DLL: только Win32, WASAPI и C++ DSP. Нужны Visual Studio 2022
C++ tools только для сборки; на целевой машине никакой runtime не требуется.

Пока нативная версия — основной режим перехвата приложения (0.5% громкости).
Кабель-режим и дополнительные выходы не используются. Автообновление
встроено: проверка при старте, раз в 30 минут и вручную по клику на версию
внизу слева. Если версия новее — появляется кнопка «Обновить».

Интерфейс — тёмный GDI: один экран с источником, пятью комнатами, уровнем
и статичной волной. Без стандартного светлого Win32-оформления. В простое
около **20 МБ** RAM, при воспроизведении — около **31 МБ**; CPU ~5% одного ядра.

## Структура

| Путь | Что это |
|---|---|
| `app/` | Python-код: GUI, живой режим, служебные скрипты |
| `app/render_room.py` | Офлайн-движок эффекта для разработки и проверки |
| `app/dev_selftest.py` | Офлайн-проверка качества (NumPy/SciPy, не входит в exe) |
| `app/updater.py` | Проверка обновлений через GitHub Releases (Python-версия) |
| `native/closet_native/` | Нативное C++-приложение: WASAPI, DSP, Win32 GUI |
| `native/hook/dsp.hpp` | DSP-движок: стена, реверб, стерео, пресеты |
| `native/` | C#-инструменты WASAPI и собранный `closet_dsp.dll` |
| `docs/analysis.md` | Разбор задачи, варианты реализации, измерения |
| `docs/GITHUB.md` | Как опубликовать репозиторий и выпускать обновления |
| `demo/` | Примеры и спектрограммы |

## Как это устроено

Перехват звука конкретного процесса через WASAPI Process Loopback. В нативной
версии захват, DSP и вывод работают в одном C++-процессе: `IAudioClient` →
`StreamRoomDsp` → `IAudioRenderClient`, без промежуточных пайпов и Python.
Python-сборка использует `native/capture.exe` + `native/closet_dsp.dll` +
PortAudio. NumPy и SciPy нужны только для офлайн-разработки
(`app/dev_selftest.py`), в собранные приложения не входят. Подробности и
измерения — в [docs/analysis.md](docs/analysis.md).

## Лицензия

Код — MIT (см. [LICENSE](LICENSE)). Примеры в `demo/src/` — по своим лицензиям,
см. [demo/ATTRIBUTION.md](demo/ATTRIBUTION.md).
