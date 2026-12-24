Forge: сатуратор (VST3)

Сборка на Windows:
1. Установить Visual Studio 2022 Community (галочка "Разработка классических приложений на C++"), CMake и Git.
2. В папке Forge выполнить:
   cmake -B build
   cmake --build build --config Release
3. Скопировать build\Forge_artefacts\Release\VST3\Forge.vst3 в C:\Program Files\Common Files\VST3
4. FL Studio: Options > Manage plugins > Find installed plugins.

Без установки программ: залить содержимое папки (вместе со скрытой .github) в репозиторий GitHub,
открыть вкладку Actions и скачать готовый Forge-Windows.
