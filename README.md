# Closet Music — музыка из соседней комнаты

[![Release](https://img.shields.io/github/v/release/Cagema/closet-music)](https://github.com/Cagema/closet-music/releases/latest)
[![CI](https://github.com/Cagema/closet-music/actions/workflows/ci.yml/badge.svg)](https://github.com/Cagema/closet-music/actions/workflows/ci.yml)

Приложение для Windows, которое делает звук приглушённым — как будто вечеринка
происходит в соседнем зале, а ты сидишь в туалете, на кухне или за стеной.

Это не эквалайзер: моделируется физика прохождения звука сквозь стену и дверь
(потеря верхов, резонанс стены, тихая утечка через щель), реверб помещения,
в котором ты находишься, и схлопывание стереокартинки.

<p align="center">
  <img src="docs/spectrum.png" alt="Спектр до и после" width="820">
</p>

## Скачать

Готовые сборки — в разделе [Releases](https://github.com/Cagema/closet-music/releases/latest):

1. Скачай `ClosetMusic-win64.zip` из последнего релиза.
2. Распакуй в любую папку (не запускай прямо из архива).
3. Запусти `ClosetMusic.exe`. Windows может показать «Система защитила ваш компьютер» —
   это из-за отсутствия цифровой подписи: «Подробнее» → «Выполнить в любом случае».

Установка не нужна: Python и все библиотеки внутри.

## Что умеет

**Вкладка «Файл»** — выбрать трек и услышать приглушённую версию:
«▶ Обработано», «A/B сравнение» (8 секунд оригинала → пауза → 8 секунд обработанного),
«Сохранить WAV…». Громкость выравнивается по оригиналу по восприятию (LUFS),
поэтому сравнение честное.

**Вкладка «Вживую»** — обрабатывать звук плеера в реальном времени. Требуется
виртуальный кабель [VB-Cable](https://vb-audio.com/Cable/):

1. Установи VB-Cable и перезагрузи компьютер.
2. Параметры → Система → Звук → Микшер громкости → у своего плеера (Яндекс Музыка,
   Spotify, браузер) выбери вывод **CABLE Input**.
3. В программе: «Вживую» → «Источник» = CABLE Input → «▶ Включить».

Устройство вывода Windows по умолчанию должно остаться обычным («Динамики»,
«Наушники»), иначе весь звук системы уйдёт в кабель.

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
.venv\Scripts\python.exe -m pip install numpy scipy soundfile sounddevice pyaudiowpatch pyinstaller

# запуск без сборки
.venv\Scripts\python.exe app\closet_gui.py

# сборка exe + zip
build.cmd
```

Сборка релиза автоматическая: пуш тега `v*` запускает GitHub Actions, который
собирает `ClosetMusic-win64.zip` и создаёт релиз.

## Структура

| Путь | Что это |
|---|---|
| `app/` | Python-код: GUI, DSP, живой режим, служебные скрипты |
| `app/render_room.py` | Движок эффекта: стена, реверб, стерео, пресеты |
| `app/live_dsp.py` | Потоковая версия DSP для реального времени |
| `app/updater.py` | Проверка обновлений через GitHub Releases |
| `native/` | C#-инструменты WASAPI: перехват звука процесса |
| `docs/analysis.md` | Разбор задачи, варианты реализации, измерения |
| `docs/GITHUB.md` | Как опубликовать репозиторий и выпускать обновления |
| `demo/` | Примеры и спектрограммы |

## Как это устроено

Перехват звука конкретного процесса через WASAPI Process Loopback
(`native/capture.exe`), DSP на numpy/scipy (фильтры + свёртка с импульсным откликом
помещения), вывод через WASAPI. Подробности и измерения — в
[docs/analysis.md](docs/analysis.md).

## Лицензия

Код — MIT (см. [LICENSE](LICENSE)). Примеры в `demo/src/` — по своим лицензиям,
см. [demo/ATTRIBUTION.md](demo/ATTRIBUTION.md).
