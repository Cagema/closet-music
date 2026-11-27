# Публикация на GitHub

Пошагово: как выложить проект, как выпускать обновления и как их получают пользователи.

## 1. Создать репозиторий

1. Зайди на [github.com/new](https://github.com/new).
2. Имя: `closet-music` (или любое).
3. **Public**, без README и без .gitignore — они уже есть в проекте.
4. Создай репозиторий, скопируй адрес вида `https://github.com/Cagema/closet-music.git`.

## 2. Ник и имя репозитория

Уже прописаны `Cagema/closet-music` — в `app/version.py` и в ссылках README.
Если назовёшь репозиторий иначе, поменяй `REPO` в `app/version.py` и ссылки в README.

## 3. Запушить проект

```powershell
cd D:\Projects\DSH_closetMusic

git init
git add .
git commit -m "Closet Music 0.1.0"
git branch -M main
git remote add origin https://github.com/Cagema/closet-music.git
git push -u origin main
```

Перед первым коммитом проверь, что git не тянет лишнее:

```powershell
git status --short
```

В списке не должно быть `.venv/`, `dist/`, `build/`, `*.exe`, `demo/*.wav`.
Всё это в `.gitignore`; бинарники собираются из исходников.

Если git ругается на имя/почту:

```powershell
git config --local user.name "Твоё Имя"
git config --local user.email "твой@email"
```

## 4. Выпустить релиз (сборка происходит сама)

Одна команда:

```powershell
.\release.cmd 0.1.3
```

Скрипт поднимет версию в `app/version.py`, добавит заголовок в `CHANGELOG.md`,
закоммитит, поставит тег `v0.1.3` и запушит. Проверить без изменений:
`.\release.cmd 0.1.3 -DryRun`.

Вручную то же самое. Важно: **Windows PowerShell 5.1 не понимает `&&`** — пиши
каждую команду с новой строки (в PowerShell 7 `&&` работает).

```powershell
# 1. отредактируй app/version.py (например на 0.1.3) и CHANGELOG.md
git commit -am "release: 0.1.3"
git tag v0.1.3
git push origin main
git push origin v0.1.3
```

Через несколько минут в разделе **Releases** появится архив. Проверить ход сборки —
вкладка **Actions**.

Если Actions не может создать релиз: Settings → Actions → General →
Workflow permissions → **Read and write permissions**.

## 5. Как пользователи получают обновления

- Скачивают свежий `ClosetMusic-win64.zip` со страницы
  `https://github.com/Cagema/closet-music/releases/latest`.
- Приложение само проверяет последний релиз при запуске и показывает внизу окна
  ссылку «Доступна версия X — скачать».

Отдельный автоапдейтер (скачивание и замена exe на лету) не нужен: архив
распаковывается в папку, а обновление — это замена папки.

## 6. Полезные мелочи

- **gh CLI** (если не хочется руками): `winget install GitHub.cli`, затем
  `gh auth login` и `gh repo create closet-music --public --source . --push`.
- **Скриншоты для README**: положи в `docs/` и вставь в README.
- **Лицензия**: уже MIT (`LICENSE`). Примеры в `demo/src/` — CC BY-SA, см.
  `demo/ATTRIBUTION.md`.
- **Версия и тег** должны совпадать — workflow это проверяет и упадёт, если
  в `app/version.py` старая версия.
