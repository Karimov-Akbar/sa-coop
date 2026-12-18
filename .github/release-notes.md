Мод для GTA San Andreas 1.0 US, с которым сюжет можно пройти вдвоём, втроём или вчетвером по сети.

## Что нового

- **Лаунчер SA-COOP.exe.** Сам находит игру, ставит и обновляет мод, запускает игру и хранит настройки. В нём список открытых игр, все обновления мода и сбор логов для отчёта об ошибке.
- **Вход по ссылке.** Хост жмёт в окне F9 «Скопировать ссылку» и отправляет её другу. Друг открывает ссылку, хост принимает заявку, и игра у друга открывается сама. В ссылке нет ни кода, ни адреса, ни пароля.
- **Приглашение через Steam.** Кнопка «Пригласить через Steam» в окне F9. Друг принимает приглашение в Steam и входит. Пока идёт игра, Steam показывает «Spacewar»: через это приложение Valve мод работает со Steam. Выключается в настройках лаунчера.
- **Открытые игры.** Хост с галочкой «В списке игр» виден всем в лаунчере и в окне F9: ник, миссия, число игроков и язык. Нажмите на игру, и хост получит вашу заявку.
- **Вернуться к хосту.** После выхода из игры хоста кнопка «Вернуться к <ник хоста>» в окне F9 входит снова без кода, даже после перезапуска игры.
- **Вход по коду там, где раньше не пускало.** Код сам ищет путь: напрямую, через TCP или через ZeroTier, встроенный в мод. Ставить программу ZeroTier не нужно.
- **Шифрование.** Всё, что идёт по сети, зашифровано. При входе по коду игра проверяет, что отвечает именно сервер хоста.
- **Громкость каждого игрока.** В окне F2 у ника кнопка с динамиком. Она открывает ползунок от 0 до 200%, «Без звука» и «100%». Громкость запоминается для каждого ника.
- **Статус в Discord.** Друзья в Discord видят вашу миссию и сколько игроков в игре. Выключается в настройках лаунчера.
- **Кузов пикапа.** В кузове Walton, Bobcat, Sadler, Picador, Yosemite или Sandking клавиша G держит игрока на любой скорости и в поворотах (#183). V включает вид от оружия, и оружие там меняется, как и на лодке.
- **Магнит у напарника-пилота.** В «Up, Up and Away!» Leviathan может вести напарник: канат и магнит работают его клавишами, и миссия засчитывает машину (#202).
- **Из воды в гидроплан.** G из воды сажает пассажиром в Skimmer, Sea Sparrow, Leviathan и Vortex (#181).
- **Попутка.** Прохожий за рулём едет дальше, когда к нему сели по G (#182).
- **Перенос вместе с машиной.** `/tp` и `/tphere` переносят игрока за рулём вместе с машиной (#187).
- **Тюнинг и нитро.** Детали тюнинга и пламя нитро видны у всех игроков, в том числе между ПК и телефоном.
- **Бензобак.** С «Уроном по напарнику» выстрел в бензобак взрывает машину, даже если в ней другой игрок.
- **Оружие модов в подарок.** Оружие с номером выше 46 передаётся в окне F2, если мод стоит у обоих (#180).
- **Запрет чит-кодов всем.** Галочка в окне F9 теперь запрещает коды и самому хосту (#185).
- **Инструкция на английском.** Рядом с `Инструкция.txt` лежит `Guide.txt`, обе переписаны простыми словами.

## Исправления

- В «Dam and Blast» напарник видит зал плотины и ту же охрану, что хост.
- В «Catalyst» другие игроки стоят на поезде, а ящики бросает и напарник (#190).
- В «Vertical Bird» подъёмник авианосца поднимает и Hydra напарника (#203).
- Тренажёры в спортзале работают и без ограничителя кадров (#191).
- Напарник, погибший в миссии, появляется у машины, мотоцикла или квадроцикла хоста, а не в больнице (#178).
- Перенос к игроку под водой ставит на поверхность, а не на дно (#214). В «The Da Nang Thang» напарник после гибели появляется на воде рядом с хостом (#211).
- «Mike Toreno» проходится и с кодом AEZAKMI: раньше миссия ждала звёзд у выезда из аэропорта.
- В «Amphibious Assault» хост плывёт по меткам туннеля и не ждёт остальных (#208).
- Ворота складов K.A.C.C. и военной базы открываются у всех (#204).
- После катсцен у особняка Мэдд Догга напарник стоит рядом с хостом (#205).
- Из-под одноместного самолёта больше не торчат ноги того, кто сел на борт (#199).
- У скинов в катсценах ровная грудь (#191).
- Дом на аэродроме Вердант Медоуз, из которого не было выхода, открывается сам (#195).
- Машина не дёргается перед камерой, когда целишься из окна без ограничителя кадров (#201).
- «Вернуть CJ» после новой игры в скине больше не оставляет CJ невидимым. У скинов из паков больше нет полос из рук.
- Свои скины, которые мод считал битыми, надеваются.
- Своя игра напарника больше не начинает миссию, когда он стоит в её маркере.
- После зависания связи на пару секунд у всех снова те же машины, люди и двери.
- Хост на телефоне сообщает открытые города, и у напарника на ПК нет звёзд за Лос-Сантосом (#190).
- Удержание кнопки входа на геймпаде сажает пассажиром и не выкидывает водителя.
- Мир хоста проверяется до загрузки: испорченное или поддельное сохранение не загрузится. Тексты и эффекты миссий хоста тоже проверяются.
- Игра больше не закрывается при запуске, если её ронял оверлей Steam.
- Убрано вечное зависание с компактным `gta_sa.exe` (#177).
- Убран вылет при выходе из игры со своим скином.
- Напарник с модом Busy Pedestrians больше не вылетает после пролога хоста.

## Установка

Проще всего скачать `SA-COOP.exe` и запустить его: лаунчер сам найдёт игру и поставит мод. Можно и по-старому: распакуйте `SA-COOP.zip` в папку игры, чтобы `coop.asi`, `install.bat` и папка `coop` оказались рядом с `gta_sa.exe`, и запустите `install.bat`. Сам мод должен лежать в папке игры, а не в папке modloader. Подробная инструкция лежит в архиве в файлах `Инструкция.txt` и `Guide.txt`.

Чтобы обновиться с прошлой версии, распакуйте архив поверх старых файлов или поставьте мод лаунчером. Настройки и прогресс напарника останутся.

У лаунчера нет цифровой подписи, поэтому Windows может показать окно «Система Windows защитила ваш компьютер». Нажмите «Подробнее» и «Выполнить в любом случае».

Версии 0.3.5 и 0.3.6 друг к другу не подключаются, поэтому обновиться нужно всем игрокам, в том числе на телефоне.

## In English

A mod for GTA San Andreas 1.0 US that lets two, three or four players go through the story together over the network.

### What's new

- **The SA-COOP.exe launcher.** It finds the game, installs and updates the mod, starts the game and keeps the settings. It also has the open games list, every update of the mod and a log collector for bug reports.
- **Joining by a link.** The host presses "Copy the link" in the F9 window and sends it to a friend. The friend opens the link, the host accepts the request, and the friend's game opens by itself. The link holds no code, address or password.
- **Steam invites.** The "Invite through Steam" button in the F9 window. The friend accepts the invite in Steam and joins. While the game runs, Steam shows "Spacewar": the mod works with Steam through this Valve app. It can be turned off in the launcher's settings.
- **Open games.** A host with "In the games list" ticked is seen by everyone in the launcher and in the F9 window: nickname, mission, number of players and language. Click a game and the host gets your request.
- **Back to the host.** After leaving the host's game, the "Back to <host>" button in the F9 window joins again without the code, even after a restart.
- **Joining by code where it failed before.** The code finds its own way: direct, over TCP or through ZeroTier built into the mod. There is no need to install the ZeroTier program.
- **Encryption.** Everything sent over the network is encrypted. Joining by code, the game checks that it is the host's server that answers.
- **Volume for every player.** In the F2 window a speaker button by each nickname opens a slider from 0 to 200%, "Mute" and "100%". The volume is kept for each nickname.
- **Discord status.** Your Discord friends see your mission and how many players are in the game. It can be turned off in the launcher's settings.
- **The pickup bed.** In the bed of a Walton, Bobcat, Sadler, Picador, Yosemite or Sandking the G key holds the player on at any speed and in turns (#183). V switches to the gun's view, and weapons can be changed there, as on a boat.
- **The magnet for a partner pilot.** In "Up, Up and Away!" the partner can fly the Leviathan: the rope and the magnet work by their keys, and the mission counts the car (#202).
- **From the water into a seaplane.** G in the water seats you as a passenger in a Skimmer, Sea Sparrow, Leviathan or Vortex (#181).
- **Hitching a ride.** A passer-by at the wheel keeps driving when you get in with G (#182).
- **Teleporting with the car.** `/tp` and `/tphere` move a player at the wheel together with the car (#187).
- **Tuning and nitro.** Tuning parts and nitro flames are seen by all players, between PC and phone too.
- **The fuel cap.** With "Friendly fire" on, a shot into the fuel cap blows up the car even with another player inside.
- **Modded weapons as gifts.** Weapons numbered above 46 can be given in the F2 window if both players have the mod (#180).
- **No cheat codes for anyone.** The box in the F9 window now bans the codes for the host too (#185).
- **An English guide.** `Guide.txt` sits next to `Инструкция.txt`, and both are rewritten in plain words.

### Fixes

- In "Dam and Blast" the partner sees the dam's hall and the same guards as the host.
- In "Catalyst" the other players stand on the train, and the partner throws crates too (#190).
- In "Vertical Bird" the carrier's lift raises the partner's Hydra too (#203).
- The gym machines work with the frame limiter off (#191).
- A partner who dies in a mission comes back by the host's car, bike or quad instead of a hospital (#178).
- Teleporting to a player under water puts you on the surface, not on the sea bed (#214). In "The Da Nang Thang" a partner who died comes back on the water by the host (#211).
- "Mike Toreno" can be passed with AEZAKMI: the mission used to wait for stars at the airport's way out.
- In "Amphibious Assault" the host swims through the tunnel's markers without waiting for the others (#208).
- The gates of the K.A.C.C. depot and the military base open for everyone (#204).
- After the cutscenes at Madd Dogg's mansion the partner stands by the host (#205).
- The legs of a player aboard a one-seat plane no longer stick out under it (#199).
- Skins' chests look right in cutscenes (#191).
- The Verdant Meadows airfield house that had no way out opens by itself (#195).
- The car no longer jerks in front of the camera when aiming from a window with the frame limiter off (#201).
- "Back to CJ" after a new game begun in a skin no longer leaves CJ invisible. Pack skins no longer have strips sticking out of their hands.
- Own skins that the mod took for broken can be put on.
- A partner's own game no longer starts a mission while they stand in its marker.
- After the connection stalls for a couple of seconds, everyone has the same cars, people and doors again.
- A host on a phone tells which cities are open, so a PC partner gets no stars outside Los Santos (#190).
- Holding the enter button on a gamepad seats you as a passenger and no longer throws the driver out.
- The host's world is checked before it loads: a broken or forged save does not load. The texts and effects of the host's missions are checked too.
- The game no longer closes at start when the Steam overlay was crashing it.
- No more endless freeze with the compact `gta_sa.exe` (#177).
- No more crash when quitting the game with an own skin on.
- A partner with the Busy Pedestrians mod no longer crashes after the host's prologue.

### Installation

The easiest way is to download `SA-COOP.exe` and run it: the launcher finds the game and installs the mod by itself. The old way works too: unpack `SA-COOP.zip` into the game folder so that `coop.asi`, `install.bat` and the `coop` folder sit next to `gta_sa.exe`, and run `install.bat`. The mod itself must be in the game folder, not in the modloader folder. The archive has detailed instructions in `Guide.txt` (English) and `Инструкция.txt` (Russian).

To update from the previous version, unpack the archive over the old files or install the mod with the launcher. The settings and the partner's progress stay.

The launcher has no digital signature, so Windows may show "Windows protected your PC". Press "More info" and "Run anyway".

Versions 0.3.5 and 0.3.6 cannot connect to each other, so all players need to update, on phones too.
