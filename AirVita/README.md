# AirVita

Homebrew PS Vita (firmware 3.60, taiHEN) qui :

- se fait voir par le Mac comme un **écran AirPlay** (Centre de contrôle → Recopie de l'écran) ;
- envoie les boutons de la Vita au Mac comme une **manette Bluetooth** (« Pro Controller »), grâce au plugin kernel de `vita-ns-controller`.

La partie AirPlay est un portage de la bibliothèque d'UxPlay (`uxplay_lib/`, avec des correctifs pour la Vita). La vidéo H.264 est décodée par le décodeur matériel de la console.

## Ce qui marche / ce qui manque (v1)

- Vidéo : oui. Le Mac envoie au maximum 960×544 et 30 images/s par défaut (réglable).
- Son : oui (AAC-ELD pendant la recopie, ALAC en AirPlay audio seul), décodé par ffmpeg. Sur le Mac, choisir « PS Vita » comme sortie son.
- Manette : boutons, croix, sticks, L/R, Select/Start. Le pavé arrière sert de ZL/ZR (haut) et L3/R3 (bas). HOME et CAPTURE sont dans le menu tactile.
- Wi-Fi et Bluetooth partagent la même puce sur la Vita : des saccades sont possibles quand les deux tournent.

## Compilation (sur le Mac)

Il faut VitaSDK avec `vita2d`, `openssl` (version 1.1.1 ou plus récente) et `zlib` :

```sh
vdpm vita2d openssl zlib
vdpm lame mpg123 ffmpeg   # pour le son
grep OPENSSL_VERSION_TEXT $VITASDK/arm-vita-eabi/include/openssl/opensslv.h
```

### 1. Le plugin kernel (modifié pour accepter AirVita)

Le fichier `vita-ns-controller/trace.c` a été modifié : le plugin accepte aussi les entrées venant de l'application `AIRV00001`.

```sh
cd ~/airplayvita/vita-ns-controller
cmake -S . -B build
cmake --build build
```

Le résultat est `build/vita_ns_controller.skprx`. **Remplace** l'ancien fichier dans `ur0:tai/` (même nom, même ligne dans `config.txt`), puis redémarre la Vita.

### 2. L'application

```sh
cd ~/airplayvita/AirVita
cmake -S . -B build
cmake --build build
```

Le résultat est `build/airvita.vpk`. Installe-le avec VitaShell.

## Utilisation

1. Lance AirVita : l'écran affiche le nom AirPlay et l'adresse IP.
2. Sur le Mac : Centre de contrôle → **Recopie de l'écran** → « PS Vita ». Tu peux aussi l'utiliser comme écran séparé.
3. Manette : si la Vita a déjà été jumelée au Mac avec Vita NS Controller, appuie sur un bouton pour reconnecter. Sinon, maintiens **NOUVEAU JUMELAGE** 2 secondes dans le menu, puis jumelle « Pro Controller » dans Réglages Système → Bluetooth.
4. Touche l'écran avant pour afficher ou masquer le menu.
5. Maintiens **SELECT + START** 2 secondes pour quitter.

## Réglages : `ux0:data/AirVita/config.txt`

```
name=PS Vita
width=960
height=544
fps=30
swap_l=0
swap_r=0
pull=1
audio=1
audio_buffer=120
```

`width`/`height` : taille annoncée au Mac (jusqu'à 1920×1088). `fps` : jusqu'à 60. `swap_l`/`swap_r` : échangent L↔ZL et R↔ZR. `audio` : 0 pour laisser le son sur le Mac. `audio_buffer` : tampon audio en ms (20 à 500) ; plus petit = moins de retard, plus grand = moins de coupures en Wi-Fi.

## Manette par le Wi-Fi (adaptateur ESP32-S3)

Au lieu du Bluetooth, la Vita peut envoyer ses touches par le Wi-Fi à un petit adaptateur ESP32-S3 branché sur le Mac, qui se présente comme une manette PS4 filaire. Voir [esp32-pad/README.md](esp32-pad/README.md), puis `pad=wifi` dans `config.txt`.

## Jouer à distance (Moonlight + Sunshine)

La recopie AirPlay ne marche que sur le réseau de la maison (c'est le Mac qui se connecte à la Vita). Hors de chez soi (4G, autre Wi-Fi), AirVita passe la main à **Moonlight** :

- **Image et son** : [Vita Moonlight](https://github.com/xyzz/vita-moonlight) sur la Vita, [Sunshine](https://github.com/LizardByte/Sunshine) sur le Mac. C'est la Vita qui se connecte au Mac : il suffit de rediriger les ports de Sunshine sur la box vers le Mac (TCP 47984, 47989, 48010 ; UDP 47998-48000, 48002, 48010).
- **Boutons** : Sunshine ne sait pas créer de manette sur macOS. Le plugin `remote-pad/` (`airvita_remote_pad.suprx`, chargé seulement dans Moonlight, section `*XYZZ00002` de taiHEN) envoie les touches de la Vita à l'adaptateur ESP32-S3 branché au Mac, qui est une vraie manette PS4 filaire. À la maison il le trouve tout seul ; à distance il l'envoie à `remote_pad_host:remote_pad_port` (port UDP redirigé par la box vers l'adaptateur).
- **Sur la Vita** : la tuile **Jouer à distance** ouvre le client Moonlight **intégré à AirVita** (`src/moonlight.c`, avec [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) et la `libgamestream` de [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) dans `third_party/`). Choix **Maison** (le Mac trouvé par l'agent) ou **Internet** (`remote_pad_host`), appairage avec le code affiché, liste des jeux de Sunshine, puis le jeu en plein écran : vidéo par le même décodeur matériel qu'AirPlay, son Opus par ffmpeg, l'écran sert de souris (glisser, toucher = clic, deux doigts = clic droit), les touches passent par la manette Bluetooth ou l'adaptateur Wi-Fi. SELECT + START (2 s) revient à AirVita (le jeu continue sur le Mac ; « Fermer le jeu » l'arrête). Le bouton « Appli Moonlight » ouvre l'application séparée, en secours.
- **Appairage automatique** : à la maison, AirVita demande à l'agent (`SUNPIN`) de taper le code dans Sunshine par son API (`https://localhost:47990/api/pin`), avec l'identifiant Sunshine enregistré par l'assistant dans `~/Library/Application Support/AirVita/sunshine.netrc`.
- **Compilation** : il faut `vdpm curl expat` (en plus de ffmpeg pour le son). Sans eux, AirVita se compile sans le client intégré et la page l'indique.

Tout s'installe avec l'assistant (étape « À distance ») :

- **Choix de Moonlight** (une ou plusieurs versions, chacune reçoit le plugin manette) : [Vita Moonlight 1.0](https://github.com/xyzz/vita-moonlight) officiel (`XYZZ00002`, recommandé) et [VitaMoon 1.0](https://github.com/LouisF37/VitaMoon) (`VMOON0001`, s'installe à côté). L'assistant les télécharge et les installe par le FTP de VitaShell.
- **Qualité de l'image** écrite dans `ux0:data/moonlight/moonlight.conf` (Vita Moonlight seulement) : 960×544 30 i/s 3 Mb/s (4G), 960×544 60 i/s 5 Mb/s (équilibré), 1280×720 60 i/s 10 Mb/s (bon Wi-Fi), plus `enable_remote_stream_optimization = 2` (local ou Internet, automatique).
- **Sunshine** : `upnp = enabled` dans `~/.config/sunshine/sunshine.conf`, pour que Sunshine ouvre lui-même ses ports sur la box (si elle accepte l'UPnP).

Réglages ajoutés dans `config.txt` :

```
remote_pad_host=maison.ddns.net   # adresse IP de la box ou nom DNS dynamique (vide = maison seulement)
remote_pad_port=47820             # port UDP redirigé vers l'adaptateur
remote_pad=1                      # 0 pour désactiver le plugin
moonlight_titleid=XYZZ00002       # application Moonlight de secours (VMOON0001 pour VitaMoon)
stream_fps=60                     # client intégré : 30 ou 60 images/s (960×544)
stream_bitrate=8000               # kb/s à la maison
stream_bitrate_internet=3000      # kb/s par Internet
stream_gamepad=0                  # 1 : envoyer aussi les touches à Sunshine (sans effet sur macOS aujourd'hui)
```

Clés du client intégré : `ux0:data/AirVita/moonlight/` (créées la première fois, jusqu'à une minute).

Journal du plugin : `ux0:data/AirVita/remote_pad.log`. Compilation seule : `cmake -S remote-pad -B remote-pad/build && cmake --build remote-pad/build`.

À savoir : le plugin envoie les touches tant que Moonlight est ouvert, y compris dans ses menus ; les paquets ne sont pas chiffrés (l'adaptateur n'accepte que la Vita associée, avec son identifiant).

## Ouvrir des applications du Mac depuis la Vita

Un petit programme, `airvita-agent`, tourne sur le Mac et attend les demandes d'AirVita sur le réseau local (ports 47800 TCP et 47801 UDP).

1. Sur le Mac, une seule fois :
   ```sh
   cd ~/airplayvita/AirVita/mac-agent
   ./install.sh
   ```
   L'agent démarre aussitôt, puis à chaque ouverture de session.
2. Choisis les applications : dans l'assistant **Installer AirVita** (étape Mac > « Choisir les applications… »), clique sur leurs icônes, 12 au maximum. Sans l'assistant, on peut aussi éditer `~/Library/Application Support/AirVita/apps.txt` : une par ligne, nom du fichier `.app` sans « .app » (`Safari`, `Steam`…), chemin complet, ou `chemin|nom affiché sur la Vita`.
3. Sur la Vita : menu tactile > **APPLIS DU MAC**. La première fois, le Mac affiche une fenêtre « AirVita » : clique **Autoriser**.
4. Touche une application pour l'ouvrir. Le bouton **MODE** passe de OUVRIR à SUR LA VITA (afficher en plein écran sur la Vita une application déjà ouverte) puis à FERMER. Une barre verte indique une application ouverte.

### Applications ouvertes

Le bouton **LISTE** de la page passe des favoris (`apps.txt`) aux **applications ouvertes** sur le Mac (celles du Dock, 16 au maximum, par ordre alphabétique). Dans cette liste, **MODE** choisit entre **SUR LA VITA** (fenêtre déplacée sur l'écran de la Vita et mise en plein écran) et **FERMER** (fermeture normale : l'application peut demander d'enregistrer, sur le Mac). Le Finder ne se ferme pas.

### Lancer la recopie depuis la Vita

Tant que rien n'est recopié, AirVita cherche l'agent sur le réseau toutes les 4 secondes et affiche « Mac "…" trouvé ». Le bouton **LANCER LA RECOPIE** (à la place de MASQUER LE MENU) demande alors au Mac de démarrer la recopie vers la Vita. Avec `auto_mirror=1` dans `config.txt`, c'est fait tout seul au lancement d'AirVita.

macOS n'a pas de commande officielle pour ça : l'agent pilote le Centre de contrôle (Recopie de l'écran > « PS Vita ») avec l'accès Accessibilité, comme si tu cliquais. Une mise à jour de macOS peut casser cette étape ; le journal de l'agent liste alors ce qu'il a trouvé. Sans réglage dans AirVita, le Mac garde ton dernier choix « recopier » ou « étendre ».

### Choisir l'écran du Mac recopié

Dans le menu, le bouton **ÉCRAN DU MAC** (dans la carte d'état, en haut à droite) ouvre la liste des écrans du Mac :

- un **écran du Mac** (intégré, moniteur externe…) : la Vita recopie celui-là ;
- **ÉCRAN SÉPARÉ** : la Vita devient un écran à part (bureau étendu) ;
- **RÉGLAGE DU MAC** : AirVita ne change plus rien, macOS décide.

Le point vert indique ce que la Vita affiche en ce moment. Le choix est appliqué tout de suite si la recopie tourne, et l'agent le garde (`screen.txt` dans `~/Library/Application Support/AirVita`) pour le réappliquer après chaque **LANCER LA RECOPIE**. L'agent passe par CoreGraphics (le même réglage que « Recopier » dans Réglages Système > Moniteurs), sans permission supplémentaire. En recopie d'un autre écran que l'écran principal, « afficher sur la Vita » place les applications sur l'écran recopié.

### Plein écran sur la Vita

En mode OUVRIR, l'application est aussi placée sur l'écran de la Vita et mise en plein écran (`app_fullscreen=0` dans `config.txt` pour ne plus le faire).

- Si le Mac utilise la Vita comme **écran séparé** (étendu), la fenêtre est déplacée sur l'écran dont le nom contient le nom de la Vita (« PS Vita »), puis mise en plein écran.
- En **recopie**, la Vita montre déjà l'écran recopié (le principal, ou celui choisi avec ÉCRAN DU MAC) : la fenêtre y est déplacée et mise en plein écran.
- Il faut donner à `airvita-agent` l'accès **Accessibilité** (Réglages Système > Confidentialité et sécurité > Accessibilité). Après chaque `install.sh`, retire-le puis remets-le dans cette liste.
- Certains jeux gèrent eux-mêmes leur plein écran et ne se laissent pas déplacer : règle alors l'écran dans les options du jeu.

Seules les applications de `apps.txt` peuvent être ouvertes ou fermées, et seulement par une Vita autorisée (liste dans `tokens.txt`, même dossier ; supprimer ce fichier retire toutes les autorisations).

macOS peut demander : d'accepter les connexions entrantes pour `airvita-agent` (pare-feu), l'accès au réseau local, et la première fois qu'on ferme une application, d'autoriser `airvita-agent` à la piloter. Réponds oui.

Journal : `~/Library/Logs/airvita-agent.log`. Désinstaller : `./uninstall.sh`.

La Vita trouve le Mac grâce à la connexion AirPlay ; sans recopie en cours, elle le cherche sur le réseau. On peut aussi forcer l'adresse avec `mac_ip=` dans `config.txt`.

## En cas de problème

Le journal est dans `ux0:data/AirVita/log.txt`. Envoie-le avec la description du problème.

## Licences

- `uxplay_lib/` : code d'UxPlay (GPL-3.0 / LGPL-2.1 selon les fichiers, voir `uxplay_lib/LICENSE.UxPlay`), modifié pour la Vita.
- `compat/plist.c` : remplace libplist (LGPL-2.1+).
- `vita-ns-controller` : licence MIT (kyokuheishin).
- Le reste d'AirVita : GPL-3.0-or-later.
