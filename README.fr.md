# AirVita

**Français** · [English](README.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Homebrew PS Vita qui transforme la console en **écran AirPlay pour le Mac** (recopie d'écran avec le son) et en **manette** pour les jeux du Mac.

- **Recopie d'écran** : la Vita apparaît comme un écran AirPlay (« PS Vita ») dans le Centre de contrôle du Mac. Vidéo H.264 décodée par la puce de la Vita, son AAC-ELD / ALAC. On choisit depuis la Vita l'écran du Mac recopié, d'en faire un écran séparé, ou la **netteté maximale** (le Mac dessine à la taille de la Vita). Le bouton **« Réactif · 60 / Net · 30 »** choisit entre fluidité et netteté quand le débit est faible.
- **Manette** : en Wi-Fi, avec **le Mac lui-même** comme manette PS4 virtuelle (1.09, autorisation Virtual HID d'Apple : aucun matériel en plus), ou avec l'adaptateur **AirVita Pad** (ESP32-S3 branché sur le Mac, vu comme une manette PS4 filaire ; nécessaire pour le mode sans box). Le Bluetooth de la Vita n'est pas utilisé : il partage la seule radio 2,4 GHz de la console avec le Wi-Fi de la recopie, qui la lui prend pendant des secondes entières (manette Bluetooth retirée en 1.04).
- **Sans box, en déplacement** (1.05) : l'adaptateur a son **propre Wi-Fi** et sert aussi de **carte réseau USB** au Mac, sur la même prise ; la recopie et la manette passent alors par lui, sans routeur ni réglage sur le Mac. À la maison, il rejoint aussi la box. Dans AirVita, la **barre Wi-Fi** sous le titre fait passer la Vita d'un réseau à l'autre.
- **Pilotage du Mac depuis la Vita** (agent du Mac) : lancer la recopie, ouvrir / fermer des applications, les afficher en plein écran sur la Vita.
- **Jeu à distance** (*expérimental*) : client Moonlight intégré à AirVita, avec Sunshine sur le Mac (à la maison ou par Internet).
- **Installer AirVita** : application Mac qui installe tout sans connaissance technique, y compris la programmation de l'adaptateur ESP32-S3.
- **Windows** (*nouveau, pas encore testé sur du vrai matériel*) : l'Assistant AirVita installe AirVita sur la Vita, programme l'adaptateur et prépare les jeux du PC avec Sunshine. Pas de recopie AirPlay de l'écran du PC (Windows ne sait pas émettre en AirPlay). Voir [`AirVita/installer-windows/`](AirVita/installer-windows/README.md).
- **Français et anglais** : AirVita (bouton FR | EN du menu), l'agent et l'assistant (sélecteur en bas à gauche) changent de langue à tout moment.

Testé sur PS Vita en firmware 3.60 (HENkaku / Enso, taiHEN, VitaShell) et macOS récent.

## Captures d'écran

| | |
|---|---|
| ![Menu (recopie, manette, son)](AirVita/docs/screenshots/vita-menu.jpg) | ![Écran du Mac recopié](AirVita/docs/screenshots/vita-screens.jpg) |
| Menu (recopie, manette, son) | Écran du Mac recopié |
| ![Passer la recopie sur un autre écran AirPlay](AirVita/docs/screenshots/vita-airplay.jpg) | ![Applications favorites du Mac](AirVita/docs/screenshots/vita-apps.jpg) |
| Passer la recopie sur un autre écran AirPlay | Applications favorites du Mac |
| ![Applications ouvertes : plein écran sur la Vita](AirVita/docs/screenshots/vita-apps-open.jpg) | ![Applications ouvertes : fermer](AirVita/docs/screenshots/vita-apps-quit.jpg) |
| Applications ouvertes : plein écran sur la Vita | Applications ouvertes : fermer |
| ![Jeu à distance (Sunshine + Moonlight intégré)](AirVita/docs/screenshots/vita-remote-play.jpg) | ![Un jeu du Mac sur la Vita](AirVita/docs/screenshots/vita-remote-play-menu.jpg) |
| Jeu à distance (Sunshine + Moonlight intégré) | Un jeu du Mac sur la Vita |

## Prérequis minimums

| Pour | Il faut |
|---|---|
| **PS Vita** | PS Vita (modèle 1000 ou 2000) en firmware **3.60 à 3.74** avec **HENkaku / Ensō ou h-encore**, **taiHEN** et **VitaShell** (son serveur FTP sert à l'installation) |
| **Mac** | **macOS 13 Ventura** ou plus récent, Apple Silicon ou Intel, sur le **même réseau** que la Vita, ou relié à l'adaptateur (sans box : laisser le **Partage Internet** désactivé pour lui) |
| **Agent du Mac** | l'accès **Accessibilité** (Réglages Système > Confidentialité et sécurité), donné une fois |
| **Manette** | l'adaptateur **AirVita Pad** : une carte **ESP32-S3 avec USB natif** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, par exemple [cette ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)) ; à la maison, un Wi-Fi **2,4 GHz** (box Wi-Fi 7 : désactiver le 802.11be) ; sans box, rien d'autre |
| **Jeu à distance** (facultatif, expérimental) | [Sunshine](https://github.com/LizardByte/Sunshine) sur le Mac ; hors de la maison, une box qui redirige les ports (ou UPnP) |
| **Compiler soi-même** | [VitaSDK](https://vitasdk.org), outils de développement d'Apple, cmake, environ 2 Go libres : `make_release.sh` installe ce qui manque. Le programme de l'ESP32-S3 est recompilé si [ESP-IDF 5.3](https://docs.espressif.com/projects/esp-idf/) est installé, sinon l'image précompilée du dépôt est utilisée |

## Sécurité

AirVita est un logiciel libre (GPL-3.0) : tout ce qui tourne sur la Vita et sur le Mac est compilé depuis ce dépôt. Aucun scan ne peut prouver qu'un programme est sans malware : voici donc ce que fait chaque partie, et comment vérifier ce que tu télécharges.

**Ce que fait chaque partie**

| Partie | Où | Accès |
|---|---|---|
| AirVita (`AirVita.vpk`) | appli Vita | réseau local uniquement : récepteur AirPlay, agent du Mac, adaptateur Wi-Fi, Sunshine (jeu à distance) ; la barre Wi-Fi ouvre seulement la page Wi-Fi des Paramètres de la Vita |
| Adaptateur AirVita Pad | ESP32-S3 branché au Mac | manette USB, carte réseau USB et Wi-Fi propre (WPA2, mot de passe choisi dans l'assistant) ; relie seulement le Mac et les appareils de son Wi-Fi, sans accès à Internet ; distribue les adresses 192.168.77.x ; ne répond qu'à la première Vita associée ; journal envoyé au Mac seulement (UDP 47822) |
| `airvita_remote_pad.suprx` | plugin utilisateur de la Vita, chargé **seulement** dans les applis Moonlight | envoie les touches à l'adaptateur Wi-Fi |
| Agent du Mac (`airvita-agent`) | LaunchAgent, ton compte utilisateur | TCP 47800 / UDP 47801 sur le réseau local ; ouvre ou ferme **seulement** les applis de `apps.txt`, **seulement** pour une Vita que tu as autorisée (code d'appairage affiché sur le Mac et la Vita, puis défi HMAC-SHA256 à chaque connexion) ; icône dans la barre des menus pour oublier une Vita ; l'accès **Accessibilité** sert à déplacer les fenêtres et à cliquer dans Recopie de l'écran du Centre de contrôle |
| Assistant | appli Mac | FTP de VitaShell, l'agent, l'ESP32-S3 en USB ; il ne télécharge que les applis Moonlight que tu coches (depuis leurs pages GitHub) et, si tu le demandes, ton adresse IP publique (api.ipify.org) |

Pas de télémétrie, pas de compte, aucune donnée envoyée ailleurs. Fichiers sur le Mac : `~/Library/Application Support/AirVita/` et `~/Library/LaunchAgents/com.airvita.agent.plist` ; désinstallation avec `AirVita/mac-agent/uninstall.sh`.

**Analyse du code** — CodeQL de GitHub analyse le code source ; les résultats sont publics dans l'[onglet Security](https://github.com/hide1983/air-vita/security/code-scanning).

**Vérifier un téléchargement** — les fichiers des versions sont compilés par [GitHub Actions](https://github.com/hide1983/air-vita/actions/workflows/release.yml) à partir du code de la version, avec une attestation de provenance signée et `SHA256SUMS.txt` :

```sh
gh attestation verify Installer-AirVita-01.09.zip -R hide1983/air-vita   # compilé depuis ce dépôt ?
shasum -a 256 -c SHA256SUMS.txt                                      # fichier intact ?
```

Chaque version donne aussi ses rapports [VirusTotal](https://www.virustotal.com). Un plugin Vita ou une appli non signée par Apple peut déclencher une fausse alerte chez un ou deux antivirus.

| Fichier v1.01 | VirusTotal |
|---|---|
| `Installer-AirVita-01.01.zip` | [rapport](https://www.virustotal.com/gui/file/0919a2d566243b587e5aacc4bc7af0d736deac4c1f8ab7cccbd42044918df565) |
| `AirVita.vpk` | [rapport](https://www.virustotal.com/gui/file/7d46f5d72f2fc107f5e0ea1e5b9df58807a728ad92e4eff33a88eeda2fd120ec) |
| `vita_ns_controller.skprx` | [rapport](https://www.virustotal.com/gui/file/e78c7d5c39bba8686354ae2e7afddb74a4b93bf422e88ee33013fdefabdb603a) |
| `airvita_remote_pad.suprx` | [rapport](https://www.virustotal.com/gui/file/08ec339fde4dfcd1f27576758c6acda27a5f59553e074d79f0108dd628817276) |

## Nouveautés de la version 1.09

- **Le Mac sert de manette, sans matériel en plus** : Apple a accordé à AirVita l'autorisation *Virtual HID*. L'assistant installe maintenant `AirVita Pad.app` à côté de l'agent : le Mac crée une manette PS4 virtuelle alimentée par la Vita en Wi-Fi (même protocole et même appairage sécurisé que l'adaptateur), avec SIP et la sécurité du Mac activés. La Vita la trouve sous le nom « <ton Mac> (Mac) ». L'adaptateur ESP32-S3 reste utile pour le mode sans box et prend le relais quand il est branché. *Testé sur le Mac de l'auteur.*

## Nouveautés de la version 1.08

- **Windows** : `AirVita-1.08-Windows-Setup.exe` installe l'**Assistant AirVita** (français / anglais) : installe AirVita sur la Vita, programme l'adaptateur AirVita Pad, prépare les jeux du PC avec Sunshine (manette virtuelle de Sunshine sous Windows : les touches de la Vita vont directement dans le jeu) et appaire la Vita avec Sunshine. Pas de recopie de l'écran du PC (Windows n'émet pas en AirPlay). *Pas encore testé sur un vrai PC Windows.* Détails : [`AirVita/installer-windows/`](AirVita/installer-windows/README.md).

## Nouveautés de la version 1.07

- **Recopie depuis un iPad ou un iPhone** : l'image ne se fige plus après la première (leurs références à long terme sont réécrites pour le décodeur de la Vita), avec le même faible retard que le Mac.

## Nouveautés de la version 1.06

- **Appairage sécurisé** : la première fois, le Mac et la Vita affichent le même code à 6 chiffres à valider ; ensuite chaque connexion est vérifiée avec une clé commune (HMAC-SHA256), et les paquets de la manette sont signés et protégés contre la répétition. Les Vitas avec un ancien AirVita doivent être mises à jour.
- **Icône dans la barre des menus** pour l'agent du Mac : Vitas autorisées, leur code d'appairage, « Oublier cette Vita ».
- **Vitas autorisées** dans l'assistant, avec un bouton Retirer.
- **Assistant signé** : signature Developer ID et notarisation Apple, macOS l'ouvre sans avertissement.

## Nouveautés de la version 1.05

- **Mode sans box** : l'adaptateur devient aussi une carte réseau USB et crée son propre Wi-Fi ; recopie et manette passent par lui. Il rejoint la box en même temps, et la manette répond sur les deux réseaux.
- **Barre Wi-Fi** dans AirVita : réseau et adresse de la Vita, ouverture directe des Paramètres Wi-Fi, suivi automatique du changement de réseau.
- **« Réactif · 60 / Net · 30 »** : à 30 images/s, chaque image reçoit deux fois plus de données.
- **Moins de retard** : le décodeur de la Vita garde 4 images au lieu de 7.
- **Netteté maximale** (page Écran du Mac) : l'écran du Mac recopie la Vita à sa définition.
- **Assistant** : nouveau programme de l'adaptateur, Wi-Fi de la box facultatif, Wi-Fi de la carte réglable, journal de la carte par l'USB.

Détails : [`AirVita/esp32-pad/README.md`](AirVita/esp32-pad/README.md).

## Contenu du dépôt

| Dossier | Rôle |
|---|---|
| [`AirVita/`](AirVita/README.md) | l'application Vita (récepteur AirPlay, son, manette, menu, client Moonlight) |
| [`AirVita/mac-agent/`](AirVita/mac-agent) | l'agent du Mac (applications, plein écran, lancement de la recopie, choix de l'écran) |
| [`AirVita/esp32-pad/`](AirVita/esp32-pad/README.md) | micrologiciel de l'adaptateur AirVita Pad (ESP32-S3 : manette, carte réseau, Wi-Fi propre) |
| [`AirVita/remote-pad/`](AirVita/remote-pad) | plugin manette pour l'application Moonlight séparée |
| [`AirVita/installer/`](AirVita/installer/README.md) | l'assistant d'installation pour Mac et le script qui fabrique la version à distribuer |
| [`AirVita/installer-windows/`](AirVita/installer-windows/README.md) | l'assistant pour Windows et son programme d'installation |

## Installation rapide

**Pour tout le monde** : télécharger l'assistant « Installer AirVita » (onglet *Releases*) et suivre ses étapes. Sous Windows : `AirVita-<version>-Windows-Setup.exe`, puis l'« Assistant AirVita ».

**Pour compiler** (VitaSDK, outils de développement d'Apple) :

```sh
cd AirVita/installer
bash make_release.sh      # compile AirVita, le plugin pour Moonlight, l'agent, le programme de l'ESP32-S3 et l'assistant
```

Ou séparément : voir [`AirVita/README.md`](AirVita/README.md).

## Soutenir le projet

AirVita est gratuit et libre. Pour soutenir son développement : [☕ buymeacoffee.com/hide1983](https://buymeacoffee.com/hide1983)

## Licences et origine du code

- **AirVita** : GPL-3.0 (voir [`LICENSE`](LICENSE)). Il contient une copie modifiée de la bibliothèque AirPlay d'[UxPlay](https://github.com/FDH2/UxPlay) (GPL-3.0) dans `AirVita/uxplay_lib/`, ainsi que [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) et la `libgamestream` de [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) (GPL-3.0) dans `AirVita/third_party/`.
- `AirVita/src/touch_map.h` (zones du pavé arrière) vient de [kyokuheishin/vita-ns-controller](https://github.com/kyokuheishin/vita-ns-controller) (licence MIT, mention dans le fichier). Jusqu'à la version 1.03, AirVita contenait aussi une copie modifiée de ce plugin noyau de manette Bluetooth ; il a été retiré en 1.04, et l'assistant l'enlève de la Vita.

Projet non affilié à Sony ni à Apple. PlayStation, PS Vita et DualShock sont des marques de Sony Interactive Entertainment ; AirPlay et macOS sont des marques d'Apple.
