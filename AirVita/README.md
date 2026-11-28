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

## Ouvrir des applications du Mac depuis la Vita

Un petit programme, `airvita-agent`, tourne sur le Mac et attend les demandes d'AirVita sur le réseau local (ports 47800 TCP et 47801 UDP).

1. Sur le Mac, une seule fois :
   ```sh
   cd ~/airplayvita/AirVita/mac-agent
   ./install.sh
   ```
   L'agent démarre aussitôt, puis à chaque ouverture de session.
2. Choisis les applications dans `~/Library/Application Support/AirVita/apps.txt` : une par ligne, 12 au maximum, avec le nom du fichier `.app` sans « .app » (`Safari`, `Steam`, `Music`, `App Store`…) ou un chemin complet.
3. Sur la Vita : menu tactile > **APPLIS DU MAC**. La première fois, le Mac affiche une fenêtre « AirVita » : clique **Autoriser**.
4. Touche une application pour l'ouvrir. Le bouton **MODE** passe de OUVRIR à SUR LA VITA (afficher en plein écran sur la Vita une application déjà ouverte) puis à FERMER. Une barre verte indique une application ouverte.

### Applications ouvertes

Le bouton **LISTE** de la page passe des favoris (`apps.txt`) aux **applications ouvertes** sur le Mac (celles du Dock, 16 au maximum, par ordre alphabétique). Dans cette liste, **MODE** choisit entre **SUR LA VITA** (fenêtre déplacée sur l'écran de la Vita et mise en plein écran) et **FERMER** (fermeture normale : l'application peut demander d'enregistrer, sur le Mac). Le Finder ne se ferme pas.

### Lancer la recopie depuis la Vita

Tant que rien n'est recopié, AirVita cherche l'agent sur le réseau toutes les 4 secondes et affiche « Mac "…" trouvé ». Le bouton **LANCER LA RECOPIE** (à la place de MASQUER LE MENU) demande alors au Mac de démarrer la recopie vers la Vita. Avec `auto_mirror=1` dans `config.txt`, c'est fait tout seul au lancement d'AirVita.

macOS n'a pas de commande officielle pour ça : l'agent pilote le Centre de contrôle (Recopie de l'écran > « PS Vita ») avec l'accès Accessibilité, comme si tu cliquais. Une mise à jour de macOS peut casser cette étape ; le journal de l'agent liste alors ce qu'il a trouvé. Le Mac garde ton dernier choix « recopier » ou « étendre ».

### Plein écran sur la Vita

En mode OUVRIR, l'application est aussi placée sur l'écran de la Vita et mise en plein écran (`app_fullscreen=0` dans `config.txt` pour ne plus le faire).

- Si le Mac utilise la Vita comme **écran séparé** (étendu), la fenêtre est déplacée sur l'écran dont le nom contient le nom de la Vita (« PS Vita »), puis mise en plein écran.
- En **recopie**, la Vita montre déjà l'écran principal : la fenêtre y est simplement mise en plein écran.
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
