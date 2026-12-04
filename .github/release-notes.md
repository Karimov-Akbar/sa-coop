Мод для GTA San Andreas 1.0 US, с которым сюжет можно пройти вдвоём, втроём или вчетвером по сети.

## Что нового

- **Голос по расстоянию.** С `proximity = 2` в разделе `[voice]` файла `coop\coop.ini` напарника дальше 60 метров или в другом помещении не слышно совсем (#155). По умолчанию голос, как раньше, становится тише с расстоянием.
- **Игра в одной сети.** Под кодом приглашения в окне F9 есть строка «В той же сети» с адресом хоста. Друг в той же сети может ввести этот адрес вместо кода, в поле можно писать и адрес с портом. Вход по коду тоже чаще находит хоста в своей сети.
- **Код приглашения надёжнее.** Код теперь из 20 символов и содержит секрет. Сервер после трёх неверных паролей минуту не пускает этот адрес, в журналах сервера нет ни кода, ни полных адресов игроков.
- **Оружие модов.** Оружие с номером выше 46 больше не пропадает после загрузки сохранения. Другие игроки видят его в руках и получают от него урон, если у них стоит тот же мод (#143, #157).
- **Лица в сценах миссий.** В сценах миссий на движке у напарника двигаются губы говорящих персонажей.
- **Речь людей без имени CJ.** Парикмахеры, продавцы, подруги и члены банды не называют героя в скине по имени: эти реплики лежат в новом файле `coop\voices\speech.pak`. Фраза «Grove Street - Home» у дома в скине звучит голосом скина.
- **Самолёт хоста в воздухе.** Напарник садится на борт одноместного самолёта хоста и в воздухе, как в «Freefall», и сходит с борта, если миссия переносит его в помещение.
- **Краны и лебёдка.** Части крана, которым управляет хост, движутся у напарника так же. Канат и лебёдка вертолёта видны другим игрокам.
- **Мотоцикл вдвоём.** Если водитель слетает с мотоцикла, пассажир слетает вместе с ним. Пассажир больше не держится за руль.
- **Подработки вдвоём.** Грузоперевозки RS Haul работают вдвоём: у присоединившегося больше не гаснет экран. В Blood Ring второй игрок чинится гаечным ключом и получает время на контрольных точках.
- **Нож со спины.** Напарник может убить ударом ножа со спины людей миссии хоста, например охрану в «Madd Dogg's Rhymes».
- **Поезда и ящики.** Поезд у напарника едет ровно. Ящики на платформах в «Catalyst» и на вилах погрузчика в «Robbing Uncle Sam» едут вместе с поездом и погрузчиком.
- **Мод в папке modloader.** Если мод положить в папку modloader, он показывает окно с просьбой перенести его в папку игры и закрывает игру. Оттуда он работать не может, а игра с его файлами в modloader вылетала.
- **Отчёты о вылетах.** При зависании `coop\crash.log` пишет стек всех потоков игры, а `coop.log` называет CLEO-скрипт, который читает память по пустому указателю.

## Исправления

- Убран чёрный экран у напарника при входе: игра бесконечно ждала одежду хоста, которой нет в его `player.img` (#163).
- Убраны вылеты: у гаража-тайника с машиной из мода, когда заполнен пул скриптов (спортзал и другие места с предметами), когда не загрузилась текстура одежды, когда скрипт спрашивает о человеке, которого уже нет (#96, #97, #145).
- CLEO-скрипт, который читает или пишет память по пустому указателю, больше не роняет игру: чтение даёт 0, запись пропускается.
- Связь меньше рвётся на плохой сети: потерянные пакеты отправляются заново быстрее.
- Оружие погибшего или арестованного напарника больше не возвращается, если он перезайдёт сразу после этого (#164).
- Чат больше не теряет буквы с модами на высокую частоту кадров (#167).
- Взятка снимает звезду со всех, кто едет в машине взявшего (#149).
- Камера пассажира меньше дрожит (#84).
- Без урона по напарнику огонь коктейля Молотова и огнемёта больше не поджигает напарника.
- Враги миссии снова нападают на хоста после того, как он поднялся.
- Если хост загружает другое сохранение, напарник получает этот мир. Оружие напарника откатывается только к тому же сохранению.
- Подарки денег и оружия во время загрузки мира больше не теряются.
- Машины из гаража Джонсонов, выданные напарнику, возвращаются хосту, если напарник ушёл.
- Двери, которые стоят одна над другой (дом CJ, особняк Мэдд Догга и ещё девять домов), у напарника больше не путаются.
- После переноса миссией у напарника остаётся ранец («Green Goo»).
- Красный домик сюжетной покупки хоста (например, аэродрома) у напарника больше не висит.
- В «Home Invasion» шум считает только звуки своего игрока.
- В «Are You Going to San Fierro?» трава после повтора миссии больше не сгорает сразу.
- В катсцене `FARL_5A` напарник больше не стоит внутри тумбы под телевизор.
- Ожидание у цели миссии не ждёт напарника в другом помещении, хост видит ники тех, кого ждут, клавиша Y снимает ожидание.
- «Общая жизнь» засчитывает гибель в машине.
- Копия другого игрока выдыхается на бегу вместе с ним, а не раньше и не позже.
- Предметы, которые создал мод, больше не попадают в сохранения.
- Выход из игры с MixSets (`SkipShutdown`) теперь сохраняет профиль напарника и останавливает сервер хоста.
- Окна F4 и U с Proper Shaders показывают персонажа, а эффекты этого мода не гаснут при открытом окне.
- Путь к сохранениям берётся так же, как его берёт сама игра (#144). Игра в папке с буквами не из языка системы работает.
- AltGr в чате больше не считается клавишей Ctrl.
- Микрофон и наушники снова работают после того, как их отключили и подключили.
- Профиль новой версии мода не затирается старой версией.

## Установка

Распакуйте `SA-COOP.zip` в папку игры, чтобы `coop.asi`, `install.bat` и папка `coop` оказались рядом с `gta_sa.exe`, и запустите `install.bat`. Сам мод должен лежать в папке игры, а не в папке modloader. Подробная инструкция лежит в архиве в файле `Инструкция.txt`, а описание мода в README репозитория.

Чтобы обновиться с прошлой версии, распакуйте архив поверх старых файлов. Настройки и прогресс напарника останутся, а `install.bat` запускать второй раз не нужно.

Версии 0.3.4 и 0.3.5 друг к другу не подключаются, поэтому обновиться нужно всем игрокам.

## In English

A mod for GTA San Andreas 1.0 US that lets two, three or four players go through the story together over the network.

### What's new

- **Voice by distance.** With `proximity = 2` in the `[voice]` section of `coop\coop.ini`, a partner farther than 60 metres or in another interior is not heard at all (#155). By default the voice still fades with distance.
- **Playing on one network.** Under the invite code the F9 window has an "In the same network" line with the host's address. A friend on the same network can type that address instead of the code, and the field also takes an address with a port. Joining by code finds a host on your own network more often too.
- **Safer invite codes.** The code now has 20 characters and carries a secret. After three wrong passwords the server keeps that address out for a minute, and the server logs hold neither the code nor the players' full addresses.
- **Weapons from mods.** Weapons numbered above 46 no longer vanish after loading a save. Other players see them in your hands and take their damage if they have the same mod (#143, #157).
- **Faces in mission scenes.** In the missions' in-engine scenes the partner sees the speakers' lips move.
- **People's speech without CJ's name.** Barbers, shop staff, girlfriends and gang members do not call a hero in a skin by name: these lines are in the new `coop\voices\speech.pak` file. "Grove Street - Home" by the house is said in the skin's voice.
- **The host's plane in the air.** The partner gets aboard the host's one-seat plane in the air too, as in "Freefall", and gets off when a mission moves them into an interior.
- **Cranes and the winch.** The parts of a crane the host works move the same way for the partner. A helicopter's rope and winch are seen by the other players.
- **Two on a bike.** When the rider comes off a bike, the passenger comes off with them. The passenger no longer holds the handlebars.
- **Side jobs together.** RS Haul trucking works for two: the player who joins no longer gets a black screen. In Blood Ring the second player is repaired by the wrench and gets time at the checkpoints.
- **Stealth kills.** The partner can stealth-kill the people of the host's mission with a knife, such as the guards in "Madd Dogg's Rhymes".
- **Trains and crates.** The partner's train runs smoothly. The crates on the flatcars in "Catalyst" and on the forklift in "Robbing Uncle Sam" ride along with the train and the forklift.
- **The mod in the modloader folder.** Put into the modloader folder, the mod shows a window asking to move it into the game folder and closes the game. It cannot work from there, and the game crashed with its files in modloader.
- **Crash reports.** On a freeze `coop\crash.log` records the stacks of all the game's threads, and `coop.log` names a CLEO script that reads memory through a null pointer.

### Fixes

- No more black screen for a partner joining: the game waited forever for host clothes missing from their `player.img` (#163).
- Fixed crashes: at a hideout garage with a car from a mod, when the script pool is full (the gym and other places with objects), when a clothes texture did not load, and when a script asks about a person who is gone (#96, #97, #145).
- A CLEO script that reads or writes memory through a null pointer no longer crashes the game: the read gives 0 and the write is skipped.
- The connection drops less on a poor network: lost packets are sent again sooner.
- A partner who died or was arrested no longer gets their weapons back by rejoining right after (#164).
- The chat no longer loses letters with high frame rate mods (#167).
- A bribe clears a star from everyone riding in the car of the player who took it (#149).
- The passenger camera shakes less (#84).
- With friendly fire off, Molotov and flamethrower fire no longer sets the partner alight.
- Mission enemies attack the host again after the host gets up.
- When the host loads another save, the partner gets that world. The partner's weapons roll back only to the same save.
- Gifts of money and weapons during a world load are no longer lost.
- Cars from the Johnson garage given to a partner go back to the host when the partner leaves.
- Doors placed one above the other (CJ's house, Madd Dogg's mansion and nine more houses) are no longer mixed up for the partner.
- The partner keeps the jetpack after a mission moves them ("Green Goo").
- The red house of the host's story purchase (such as the airstrip) no longer hangs on the partner's map.
- In "Home Invasion" the noise counts only your own player's sounds.
- In "Are You Going to San Fierro?" the weed no longer burns at once after a retry.
- In the `FARL_5A` cutscene the partner no longer stands inside the TV stand.
- The wait at a mission's objective skips a partner in another interior, the host sees whom it waits for, and Y stops the wait.
- "Shared life" counts a death in a car.
- Another player's copy runs out of breath together with them, not sooner or later.
- Objects made by the mod no longer get into saves.
- Quitting the game with MixSets (`SkipShutdown`) now saves the partner's profile and stops the host's server.
- The F4 and U windows show the character with Proper Shaders, and that mod's effects stay on while the window is open.
- The saves path is taken the way the game itself takes it (#144). A game folder with letters outside the system language works.
- AltGr in the chat no longer counts as Ctrl.
- The microphone and headphones work again after being unplugged and plugged back in.
- A profile of a newer mod version is not overwritten by an older one.

### Installation

Unpack `SA-COOP.zip` into the game folder so that `coop.asi`, `install.bat` and the `coop` folder sit next to `gta_sa.exe`, and run `install.bat`. The mod itself must be in the game folder, not in the modloader folder. The archive has detailed instructions in `Инструкция.txt` (Russian), and the repository's README describes the mod.

To update from the previous version, unpack the archive over the old files. The settings and the partner's progress stay, and `install.bat` does not need to run again.

Versions 0.3.4 and 0.3.5 cannot connect to each other, so all players need to update.
