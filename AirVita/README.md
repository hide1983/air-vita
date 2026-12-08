# AirVita

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Homebrew PS Vita (firmware 3.60, HENkaku / Enso, taiHEN) qui :

- se fait voir par le Mac comme un **écran AirPlay** (Centre de contrôle → Recopie de l'écran), avec le son ;
- envoie les boutons de la Vita au Mac comme une **manette**, en Wi-Fi vers l'adaptateur **AirVita Pad** (ESP32-S3 branché sur le Mac, vu comme une manette PS4 filaire) ;
- pilote le Mac grâce à l'**agent du Mac** : lancer la recopie, choisir l'écran recopié, ouvrir / fermer des applications et les mettre en plein écran sur la Vita ;
- joue aux jeux du Mac **à distance** avec un client Moonlight intégré (Sunshine sur le Mac), *expérimental*.

La partie AirPlay est un portage de la bibliothèque d'UxPlay (`uxplay_lib/`, avec des correctifs pour la Vita). La vidéo H.264 est décodée par le décodeur matériel de la console.

## Captures d'écran

| | |
|---|---|
| ![Menu (recopie, manette, son)](docs/screenshots/vita-menu.jpg) | ![Écran du Mac recopié](docs/screenshots/vita-screens.jpg) |
| Menu (recopie, manette, son) | Écran du Mac recopié |
| ![Passer la recopie sur un autre écran AirPlay](docs/screenshots/vita-airplay.jpg) | ![Applications favorites du Mac](docs/screenshots/vita-apps.jpg) |
| Passer la recopie sur un autre écran AirPlay | Applications favorites du Mac |
| ![Applications ouvertes : plein écran sur la Vita](docs/screenshots/vita-apps-open.jpg) | ![Applications ouvertes : fermer](docs/screenshots/vita-apps-quit.jpg) |
| Applications ouvertes : plein écran sur la Vita | Applications ouvertes : fermer |
| ![Jeu à distance (Sunshine + Moonlight intégré)](docs/screenshots/vita-remote-play.jpg) | ![Un jeu du Mac sur la Vita](docs/screenshots/vita-remote-play-menu.jpg) |
| Jeu à distance (Sunshine + Moonlight intégré) | Un jeu du Mac sur la Vita |

## Prérequis minimums

| Pour | Il faut |
|---|---|
| **PS Vita** | PS Vita (modèle 1000 ou 2000) en firmware **3.60 à 3.74** avec **HENkaku / Ensō ou h-encore**, **taiHEN** et **VitaShell** (son serveur FTP sert à l'installation) |
| **Mac** | **macOS 13 Ventura** ou plus récent, Apple Silicon ou Intel, sur le **même réseau** que la Vita |
| **Agent du Mac** | l'accès **Accessibilité** (Réglages Système > Confidentialité et sécurité), donné une fois |
| **Manette** | l'adaptateur **AirVita Pad** : une carte **ESP32-S3 avec USB natif** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, par exemple [cette ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)) et un Wi-Fi **2,4 GHz** (box Wi-Fi 7 : désactiver le 802.11be) |
| **Jeu à distance** (facultatif, expérimental) | [Sunshine](https://github.com/LizardByte/Sunshine) sur le Mac ; hors de la maison, une box qui redirige les ports (ou UPnP) |
| **Compiler soi-même** | [VitaSDK](https://vitasdk.org), outils de développement d'Apple, cmake, environ 2 Go libres (programme de l'ESP32 compris) : `make_release.sh` installe ce qui manque |

## Langue

AirVita, l'agent du Mac et l'assistant d'installation existent en **français** et en **anglais**, et la langue se change à tout moment :

- **sur la Vita** : bouton **FR | EN** en haut du menu (à côté du titre). Le choix est gardé dans `config.txt` (`lang=fr` ou `lang=en`) et envoyé à l'agent : ses réponses (messages affichés sur la Vita) suivent la langue de la Vita ;
- **dans l'assistant** : sélecteur **Français | English** en bas de la colonne de gauche. Il règle aussi la langue de la Vita (envoyée avec les réglages) et celle des fenêtres de l'agent sur le Mac (`lang.txt` dans `~/Library/Application Support/AirVita`) ;
- **scripts** (`install.sh`, `make_release.sh`) : langue de macOS, ou `AIRVITA_LANG=fr` / `AIRVITA_LANG=en`.

## Ce qui marche

- Vidéo : jusqu'à 1920×1088 et 60 images/s annoncées au Mac (960×544 et 60 images/s par défaut).
- Son : AAC-ELD pendant la recopie, ALAC en AirPlay audio seul, décodé par ffmpeg. Sur le Mac, choisir l'écran de la Vita comme sortie son si besoin.
- Manette : boutons, croix, sticks, L/R, Select/Start. Le pavé arrière sert de ZL/ZR (haut) et L3/R3 (bas). HOME et CAPTURE sont dans le menu tactile.
- Pas de Bluetooth : sur la Vita, Wi-Fi et Bluetooth partagent une seule radio 2,4 GHz, et le Wi-Fi de la recopie la prend au Bluetooth pendant des secondes entières (touches perdues, liaison coupée). La manette Bluetooth des versions 1.03 et antérieures a été retirée en 1.04 ; l'assistant enlève son plugin de la Vita.

## Installation

Le plus simple : l'assistant **Installer AirVita** (voir [installer/README.md](installer/README.md)), qui installe tout sans Terminal.

### Compilation (sur le Mac)

Il faut [VitaSDK](https://vitasdk.org) et ces paquets (`make_release.sh` les installe tout seul s'ils manquent, et propose même d'installer VitaSDK) :

```sh
vdpm install taihen zlib libpng libvita2d openssl-1.1.1 curl expat   # pas le paquet « openssl » (1.0.2, en conflit)
vdpm install lame mpg123 ffmpeg                               # son et client Moonlight
```

Tout d'un coup (plugin, AirVita, plugin pour Moonlight, programme de l'ESP32-S3, agent, assistant) :

```sh
cd ~/airplayvita/AirVita/installer
bash make_release.sh
```

Ou séparément :

```sh
# l'application
cd ~/airplayvita/AirVita && cmake -S . -B build && cmake --build build
# l'agent du Mac
cd ~/airplayvita/AirVita/mac-agent && ./install.sh
```

Le VPK `build/airvita.vpk` s'installe avec VitaShell. Le programme de l'adaptateur : voir [esp32-pad/README.md](esp32-pad/README.md).

## Utilisation

1. Lance AirVita : le menu affiche le nom AirPlay, l'adresse IP, l'état de la manette et du son.
2. Recopie : touche **LANCER LA RECOPIE** (l'agent du Mac la démarre), ou sur le Mac : Centre de contrôle → **Recopie de l'écran** → « PS Vita ».
3. Manette : branche l'adaptateur AirVita Pad au Mac ; AirVita le trouve tout seul, sur la box comme sur le Wi-Fi de la carte (touche la tuile **Adaptateur Wi-Fi** pour relancer la recherche).
4. Sans box : sur la Vita, rejoins le Wi-Fi de la carte (choisi dans l'assistant). La recopie passe alors par la carte, branchée au Mac.
4. Touche l'écran avant pour afficher ou masquer le menu.
5. Maintiens **SELECT + START** 2 secondes pour quitter.

Tuiles du menu : Home / PS, Capture, L / ZL et R / ZR (inverser), Adaptateur Wi-Fi, Applis du Mac, Jouer à distance, Lancer la recopie / Masquer. En haut : **FR | EN** ; sous le titre, la **barre Wi-Fi** (réseau et adresse de la Vita ; la toucher ouvre les Paramètres Wi-Fi pour passer de la box au Wi-Fi de la carte) et le bouton **« Réactif · 60 » / « Net · 30 »** (images par seconde demandées au Mac : à 30, deux fois plus de données par image, image plus nette quand le débit est faible, un peu plus de retard). Dans la carte d'état : **Écran du Mac**.

## Réglages : `ux0:data/AirVita/config.txt`

```
name=PS Vita          # nom de l'écran AirPlay
width=960             # taille annoncée au Mac (jusqu'à 1920×1088)
height=544
fps=60                # 60 ou 30 (bouton « Réactif · 60 / Net · 30 »)
pull=1
audio=1               # 0 : le son reste sur le Mac
audio_buffer=120      # tampon audio en ms (20 à 500) : plus petit = moins de retard
lang=fr               # fr ou en (bouton FR | EN du menu)
swap_l=0              # 1 : échange L et ZL
swap_r=0              # 1 : échange R et ZR
pad_ip=               # adresse fixe de l'adaptateur (laisser vide : il a deux adresses, box et Wi-Fi de la carte)
wifi_uri=             # page ouverte par la barre Wi-Fi (settings_dlg:wifi par défaut)
mac_ip=               # adresse du Mac si la recherche échoue
app_fullscreen=1      # 0 : ne pas mettre en plein écran les applications ouvertes
auto_mirror=0         # 1 : lancer la recopie à l'ouverture d'AirVita
```

## Manette par le Wi-Fi (le Mac ou l'adaptateur ESP32-S3)

La Vita envoie ses touches par le Wi-Fi, au choix :

- **au Mac lui-même** (1.09) : `AirVita Pad.app`, installée avec l'agent, crée une manette PS4 virtuelle (même protocole que l'adaptateur, la Vita la voit sous le nom « <Mac> (Mac) »). Elle utilise l'autorisation **Virtual HID** accordée par Apple au projet (`com.apple.developer.hid.virtual.device`, profil d'approvisionnement Developer ID de `com.airvita.vpad`) : rien à désactiver sur le Mac. Pour la couper : `off` dans `~/Library/Application Support/AirVita/virtualpad.txt` ;
- **à un petit adaptateur ESP32-S3** branché sur le Mac, qui se présente comme une manette PS4 filaire. Voir [esp32-pad/README.md](esp32-pad/README.md) ; l'assistant programme la carte. Il reste nécessaire pour le mode sans box ; quand il est branché, la manette virtuelle du Mac se tait et lui laisse la place.

## Ouvrir des applications du Mac depuis la Vita

Un petit programme, `airvita-agent`, tourne sur le Mac et attend les demandes d'AirVita sur le réseau local (ports 47800 TCP et 47801 UDP).

1. Installe-le avec l'assistant (étape Mac), ou à la main : `cd ~/airplayvita/AirVita/mac-agent && ./install.sh`. Il démarre aussitôt, puis à chaque ouverture de session.
2. Choisis les applications : dans l'assistant (étape Mac > « Choisir les applications… »), clique sur leurs icônes, 12 au maximum. On peut aussi éditer `~/Library/Application Support/AirVita/apps.txt` : une par ligne, nom du fichier `.app` sans « .app » (`Safari`, `Steam`…), chemin complet, ou `chemin|nom affiché sur la Vita`.
3. Sur la Vita : **APPLIS DU MAC**. La première fois, le Mac affiche une fenêtre « AirVita » : clique **Autoriser**.
4. Touche une application pour l'ouvrir. Le bouton **MODE** passe de OUVRIR à SUR LA VITA (afficher en plein écran sur la Vita une application déjà ouverte) puis à FERMER. Un point vert indique une application ouverte.

### Applications ouvertes

Le sélecteur **Favoris | Ouvertes** en haut de la page passe des favoris (`apps.txt`) aux **applications ouvertes** sur le Mac (celles du Dock, 16 au maximum, par ordre alphabétique). Dans cette liste, **MODE** choisit entre **SUR LA VITA** (fenêtre déplacée sur l'écran de la Vita et mise en plein écran) et **FERMER** (fermeture normale : l'application peut demander d'enregistrer, sur le Mac). Le Finder ne se ferme pas.

### Lancer la recopie depuis la Vita

Tant que rien n'est recopié, AirVita cherche l'agent sur le réseau toutes les 4 secondes et affiche « … est prêt ». Le bouton **LANCER LA RECOPIE** demande alors au Mac de démarrer la recopie vers la Vita. Avec `auto_mirror=1`, c'est fait tout seul au lancement d'AirVita.

macOS n'a pas de commande officielle pour ça : l'agent pilote le Centre de contrôle (Recopie de l'écran > « PS Vita ») avec l'accès Accessibilité, comme si tu cliquais. Une mise à jour de macOS peut casser cette étape ; le journal de l'agent liste alors ce qu'il a trouvé.

### Choisir l'écran du Mac recopié

Le bouton **ÉCRAN DU MAC** (dans la carte d'état du menu) ouvre la liste des écrans du Mac :

- un **écran du Mac** (intégré, moniteur externe…) : la Vita recopie celui-là ;
- **ÉCRAN SÉPARÉ** : la Vita devient un écran à part (bureau étendu) ;
- **NETTETÉ MAXIMALE** : l'inverse, l'écran principal du Mac recopie la Vita, mise à sa meilleure définition (jusqu'à 1280×720) ; le Mac dessine directement à la taille envoyée, sans double réduction (l'écran du Mac est plus grossier pendant ce temps) ;
- **RÉGLAGE DU MAC** : AirVita ne change plus rien, macOS décide.

Le point vert indique ce que la Vita affiche en ce moment. Le choix est appliqué tout de suite si la recopie tourne, et l'agent le garde (`screen.txt` dans `~/Library/Application Support/AirVita`) pour le réappliquer après chaque **LANCER LA RECOPIE**. L'agent passe par CoreGraphics (le même réglage que « Recopier » dans Réglages Système > Moniteurs), sans permission supplémentaire.

### Passer la recopie sur un autre écran AirPlay

Sur la page **ÉCRAN DU MAC**, le bouton **AUTRE AIRPLAY** liste les écrans AirPlay que voit le Mac (Apple TV, téléviseur compatible AirPlay, autre Vita…), comme dans Centre de contrôle > Recopie de l'écran. Toucher un écran y envoie la recopie à la place de la Vita (l'agent coche l'écran puis décoche la Vita) ; toucher **Cette Vita** la ramène sur la Vita, avec l'écran du Mac choisi plus haut. L'écran en cours de recopie est en couleur, avec un point vert. Pour faire la liste, l'agent ouvre le Centre de contrôle quelques secondes sur le Mac.

Tant que la recopie est sur un autre écran, les applications suivent : dans **APPLIS DU MAC**, OUVRIR (avec `app_fullscreen=1`) et SUR « … » déplacent l'application sur cet écran et la mettent en plein écran. Si l'autre écran est en écran séparé, la fenêtre va sur lui ; s'il recopie un écran du Mac, elle va sur l'écran qu'il recopie. L'agent retient cet écran (`airplay_target.txt`) jusqu'au retour sur la Vita (**Cette Vita** ou **LANCER LA RECOPIE**).

### Plein écran sur la Vita

En mode OUVRIR, l'application est aussi placée sur l'écran de la Vita et mise en plein écran (`app_fullscreen=0` pour ne plus le faire).

- Si le Mac utilise la Vita comme **écran séparé**, la fenêtre est déplacée sur l'écran dont le nom contient le nom de la Vita (« PS Vita »), puis mise en plein écran.
- En **recopie**, la fenêtre va sur l'écran recopié (le principal, ou celui choisi avec ÉCRAN DU MAC) et passe en plein écran.
- Il faut donner à `airvita-agent` l'accès **Accessibilité** (Réglages Système > Confidentialité et sécurité > Accessibilité). Après chaque `install.sh`, retire-le puis remets-le dans cette liste.
- Certains jeux gèrent eux-mêmes leur plein écran et ne se laissent pas déplacer : règle alors l'écran dans les options du jeu.

Seules les applications de `apps.txt` peuvent être ouvertes ou fermées, et seulement par une Vita autorisée (liste dans `tokens.txt`, même dossier ; supprimer ce fichier retire toutes les autorisations).

macOS peut demander : d'accepter les connexions entrantes pour `airvita-agent` (pare-feu), l'accès au réseau local, et la première fois qu'on ferme une application, d'autoriser `airvita-agent` à la piloter. Réponds oui.

Journal : `~/Library/Logs/airvita-agent.log`. Désinstaller : `./uninstall.sh`.

La Vita trouve le Mac grâce à la connexion AirPlay ; sans recopie en cours, elle le cherche sur le réseau. On peut aussi forcer l'adresse avec `mac_ip=`.

## Jouer à distance (Moonlight + Sunshine)

> **Expérimental.** Le jeu à distance par Sunshine en est encore à ses débuts : appairage, image, son ou touches peuvent ne pas marcher sur toutes les installations. Les rapports de bugs sont les bienvenus (issues sur GitHub, avec `ux0:data/AirVita/log.txt`).

La recopie AirPlay ne marche que sur le réseau de la maison (c'est le Mac qui se connecte à la Vita). Pour jouer aux jeux du Mac, à la maison ou ailleurs (4G, autre Wi-Fi) :

- **Image et son** : [Sunshine](https://github.com/LizardByte/Sunshine) sur le Mac, client Moonlight **intégré à AirVita** (`src/moonlight.c`, avec [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) et la `libgamestream` de [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) dans `third_party/`). C'est la Vita qui se connecte au Mac : hors de chez soi, il suffit de rediriger les ports de Sunshine sur la box vers le Mac (TCP 47984, 47989, 48010 ; UDP 47998-48000, 48002, 48010), ou de laisser Sunshine les ouvrir (UPnP).
- **Sur la Vita** : la tuile **Jouer à distance**. Choix **Maison** (le Mac trouvé par l'agent) ou **Internet** (`remote_pad_host`), appairage avec le code affiché, liste des jeux de Sunshine, puis le jeu en plein écran : vidéo par le même décodeur matériel qu'AirPlay, son Opus par ffmpeg, l'écran sert de souris (glisser, toucher = clic, deux doigts = clic droit). SELECT + START (2 s) revient à AirVita (le jeu continue sur le Mac ; « Fermer le jeu » l'arrête). Le bouton « Appli Moonlight » ouvre l'application séparée, en secours.
- **Boutons** : Sunshine ne sait pas créer de manette sur macOS. Les touches passent par la manette virtuelle du Mac (`AirVita Pad.app`) ou par l'adaptateur ESP32-S3 ; à distance, rediriger le port UDP 47820 vers le Mac ou vers l'adaptateur. Avec l'application Moonlight séparée, le plugin `remote-pad/` (`airvita_remote_pad.suprx`, sections `*XYZZ00002` et `*VMOON0001` de taiHEN) envoie les touches à l'adaptateur ; à distance il les envoie à `remote_pad_host:remote_pad_port` (port UDP redirigé par la box vers l'adaptateur).
- **Appairage automatique** : à la maison, AirVita demande à l'agent (`SUNPIN`) de taper le code dans Sunshine par son API (`https://localhost:47990/api/pin`), avec l'identifiant Sunshine enregistré par l'assistant dans `~/Library/Application Support/AirVita/sunshine.netrc`.
- **Compilation** : il faut `vdpm curl expat` (en plus de ffmpeg). Sans eux, AirVita se compile sans le client intégré et la page l'indique.

L'assistant (étape « À distance ») installe Sunshine (lien), les applications Moonlight choisies ([Vita Moonlight](https://github.com/xyzz/vita-moonlight) `XYZZ00002`, [VitaMoon](https://github.com/LouisF37/VitaMoon) `VMOON0001`), la qualité d'image, le plugin manette, `upnp = enabled` dans `~/.config/sunshine/sunshine.conf` et ces réglages :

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

Clés du client intégré : `ux0:data/AirVita/moonlight/` (créées la première fois, jusqu'à une minute). Journal du plugin : `ux0:data/AirVita/remote_pad.log`.

## En cas de problème

Le journal est dans `ux0:data/AirVita/log.txt` (sur la Vita) et `~/Library/Logs/airvita-agent.log` (sur le Mac). Envoie-les avec la description du problème.

**Erreur C2-12828-1 au lancement d'AirVita** — l'application a planté. Active **Enable unsafe homebrew** dans Paramètres > HENkaku Settings (AirVita en a besoin, et depuis la version 01.03 elle le dit au lieu de planter), désactive tes autres plugins le temps d'un essai, et vérifie qu'il reste de la place sur la carte mémoire. Si ça plante encore, envoie `log.txt` et le fichier `ux0:data/psp2core-….psp2dmp` indiqué dans l'erreur.

## Licences

- `uxplay_lib/` : code d'UxPlay (GPL-3.0 / LGPL-2.1 selon les fichiers, voir `uxplay_lib/LICENSE.UxPlay`), modifié pour la Vita.
- `compat/plist.c` : remplace libplist (LGPL-2.1+).
- `third_party/moonlight-common-c` (GPL-3.0) et `third_party/libgamestream` (GPL-3.0, moonlight-embedded), voir leurs `README.AirVita`.
- `sce_gap.ld` : d'après juanjsebgarcia/vita-moonlight (GPL-3.0).
- `src/touch_map.h` : vient de vita-ns-controller, licence MIT (kyokuheishin), mention dans le fichier.
- Le reste d'AirVita : GPL-3.0-or-later.
