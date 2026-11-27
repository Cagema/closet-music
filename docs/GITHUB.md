# Публикация на GitHub

Пошагово: как выложить проект, как выпускать обновления и как их получают пользователи.

## 1. Создать репозиторий

1. Зайди на [github.com/new](https://github.com/new).
2. Имя: `closet-music` (или любое).
3. **Public**, без README и без .gitignore — они уже есть в проекте.
4. Создай репозиторий, скопируй адрес вида `https://github.com/ТВОЙ_НИК/closet-music.git`.

## 2. Подставить свой ник

В двух местах заменить `USERNAME`:

- `app/version.py` → `REPO = "ТВОЙ_НИК/closet-music"` (от этого работает проверка обновлений);
- `README.md` → ссылки в разделе «Скачать».

## 3. Запушить проект

```powershell
cd D:\Projects\DSH_closetMusic

git init
git add .
git commit -m "Closet Music 0.1.0"
git branch -M main
git remote add origin https://github.com/ТВОЙ_НИК/closet-music.git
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

Сборка описана в `.github/workflows/release.yml`: пуш тега `v*` запускает
GitHub Actions, он собирает `ClosetMusic-win64.zip` и создаёт релиз.

```powershell
# поднять версию в app/version.py (например 0.1.1)
git commit -am "release: 0.1.1"
git tag v0.1.1
git push origin main --tags
```

Через несколько минут в разделе **Releases** появится архив. Проверить ход сборки —
вкладка **Actions**.

Если Actions не может создать релиз: Settings → Actions → General →
Workflow permissions → **Read and write permissions**.

## 5. Как пользователи получают обновления

- Скачивают свежий `ClosetMusic-win64.zip` со страницы
  `https://github.com/ТВОЙ_НИК/closet-music/releases/latest`.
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
