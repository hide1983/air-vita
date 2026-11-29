# AirVita

**Français** · [English](README.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Homebrew PS Vita qui transforme la console en **écran AirPlay pour le Mac** (recopie d'écran avec le son) et en **manette** pour les jeux du Mac.

- **Recopie d'écran** : la Vita apparaît comme un écran AirPlay (« PS Vita ») dans le Centre de contrôle du Mac. Vidéo H.264 décodée par la puce de la Vita, son AAC-ELD / ALAC. On choisit depuis la Vita l'écran du Mac recopié, ou d'en faire un écran séparé.
- **Manette** : en Bluetooth (la Vita se présente comme une manette PS4 ou Pro Controller), ou en Wi-Fi avec l'adaptateur **AirVita Pad** (ESP32-S3 branché sur le Mac, vu comme une manette PS4 filaire).
- **Pilotage du Mac depuis la Vita** (agent du Mac) : lancer la recopie, ouvrir / fermer des applications, les afficher en plein écran sur la Vita.
- **Jeu à distance** (*expérimental*) : client Moonlight intégré à AirVita, avec Sunshine sur le Mac (à la maison ou par Internet).
- **Installer AirVita** : application Mac qui installe tout sans connaissance technique, y compris la programmation de l'adaptateur ESP32-S3.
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
| **Manette Bluetooth** | firmware **3.60** uniquement (le plugin noyau ne s'active pas sur les autres versions) ; sinon, l'adaptateur Wi-Fi |
| **Mac** | **macOS 13 Ventura** ou plus récent, Apple Silicon ou Intel, sur le **même réseau** que la Vita |
| **Agent du Mac** | l'accès **Accessibilité** (Réglages Système > Confidentialité et sécurité), donné une fois |
| **Adaptateur Wi-Fi** (facultatif) | une carte **ESP32-S3 avec USB natif** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, par exemple [cette ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)) et un Wi-Fi **2,4 GHz** (box Wi-Fi 7 : désactiver le 802.11be) |
| **Jeu à distance** (facultatif, expérimental) | [Sunshine](https://github.com/LizardByte/Sunshine) sur le Mac ; hors de la maison, une box qui redirige les ports (ou UPnP) |
| **Compiler soi-même** | [VitaSDK](https://vitasdk.org), outils de développement d'Apple, cmake, environ 2 Go libres (programme de l'ESP32 compris) : `make_release.sh` installe ce qui manque |

## Sécurité

AirVita est un logiciel libre (GPL-3.0) : tout ce qui tourne sur la Vita et sur le Mac est compilé depuis ce dépôt. Aucun scan ne peut prouver qu'un programme est sans malware : voici donc ce que fait chaque partie, et comment vérifier ce que tu télécharges.

**Ce que fait chaque partie**

| Partie | Où | Accès |
|---|---|---|
| AirVita (`AirVita.vpk`) | appli Vita | réseau local uniquement : récepteur AirPlay, agent du Mac, adaptateur Wi-Fi, Sunshine (jeu à distance) |
| `vita_ns_controller.skprx` | plugin **noyau** de la Vita (taiHEN), manette Bluetooth seulement | la pile Bluetooth de la Vita ; il reste inactif sur un autre firmware que 3.60 |
| `airvita_remote_pad.suprx` | plugin utilisateur de la Vita, chargé **seulement** dans les applis Moonlight | envoie les touches à l'adaptateur Wi-Fi |
| Agent du Mac (`airvita-agent`) | LaunchAgent, ton compte utilisateur | TCP 47800 / UDP 47801 sur le réseau local ; ouvre ou ferme **seulement** les applis de `apps.txt`, **seulement** pour une Vita que tu as autorisée ; l'accès **Accessibilité** sert à déplacer les fenêtres et à cliquer dans Recopie de l'écran du Centre de contrôle |
| Assistant | appli Mac | FTP de VitaShell, l'agent, l'ESP32-S3 en USB ; il ne télécharge que les applis Moonlight que tu coches (depuis leurs pages GitHub) et, si tu le demandes, ton adresse IP publique (api.ipify.org) |

Pas de télémétrie, pas de compte, aucune donnée envoyée ailleurs. Fichiers sur le Mac : `~/Library/Application Support/AirVita/` et `~/Library/LaunchAgents/com.airvita.agent.plist` ; désinstallation avec `AirVita/mac-agent/uninstall.sh`.

**Analyse du code** — CodeQL de GitHub analyse le code source ; les résultats sont publics dans l'[onglet Security](https://github.com/hide1983/air-vita/security/code-scanning).

**Vérifier un téléchargement** — les fichiers des versions sont compilés par [GitHub Actions](https://github.com/hide1983/air-vita/actions/workflows/release.yml) à partir du code de la version, avec une attestation de provenance signée et `SHA256SUMS.txt` :

```sh
gh attestation verify Installer-AirVita-01.01.zip -R hide1983/air-vita   # compilé depuis ce dépôt ?
shasum -a 256 -c SHA256SUMS.txt                                      # fichier intact ?
```

Chaque version donne aussi ses rapports [VirusTotal](https://www.virustotal.com). Un plugin noyau ou une appli non signée par Apple peut déclencher une fausse alerte chez un ou deux antivirus.

| Fichier v1.01 | VirusTotal |
|---|---|
| `Installer-AirVita-01.01.zip` | [rapport](https://www.virustotal.com/gui/file/0919a2d566243b587e5aacc4bc7af0d736deac4c1f8ab7cccbd42044918df565) |
| `AirVita.vpk` | [rapport](https://www.virustotal.com/gui/file/7d46f5d72f2fc107f5e0ea1e5b9df58807a728ad92e4eff33a88eeda2fd120ec) |
| `vita_ns_controller.skprx` | [rapport](https://www.virustotal.com/gui/file/e78c7d5c39bba8686354ae2e7afddb74a4b93bf422e88ee33013fdefabdb603a) |
| `airvita_remote_pad.suprx` | [rapport](https://www.virustotal.com/gui/file/08ec339fde4dfcd1f27576758c6acda27a5f59553e074d79f0108dd628817276) |

## Contenu du dépôt

| Dossier | Rôle |
|---|---|
| [`AirVita/`](AirVita/README.md) | l'application Vita (récepteur AirPlay, son, manette, menu, client Moonlight) |
| [`AirVita/mac-agent/`](AirVita/mac-agent) | l'agent du Mac (applications, plein écran, lancement de la recopie, choix de l'écran) |
| [`AirVita/esp32-pad/`](AirVita/esp32-pad/README.md) | micrologiciel de l'adaptateur manette Wi-Fi (ESP32-S3) |
| [`AirVita/remote-pad/`](AirVita/remote-pad) | plugin manette pour l'application Moonlight séparée |
| [`AirVita/installer/`](AirVita/installer/README.md) | l'assistant d'installation pour Mac et le script qui fabrique la version à distribuer |
| [`vita-ns-controller/`](vita-ns-controller/README.md) | le plugin noyau de manette Bluetooth (version modifiée, voir plus bas) |

## Installation rapide

**Pour tout le monde** : télécharger l'assistant « Installer AirVita » (onglet *Releases*) et suivre ses étapes.

**Pour compiler** (VitaSDK, outils de développement d'Apple) :

```sh
cd AirVita/installer
bash make_release.sh      # compile le plugin, AirVita, l'agent, le programme de l'ESP32-S3 et l'assistant
```

Ou séparément : voir [`AirVita/README.md`](AirVita/README.md).

## Soutenir le projet

AirVita est gratuit et libre. Pour soutenir son développement : [☕ buymeacoffee.com/hide1983](https://buymeacoffee.com/hide1983)

## Licences et origine du code

- **AirVita** : GPL-3.0 (voir [`LICENSE`](LICENSE)). Il contient une copie modifiée de la bibliothèque AirPlay d'[UxPlay](https://github.com/FDH2/UxPlay) (GPL-3.0) dans `AirVita/uxplay_lib/`, ainsi que [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) et la `libgamestream` de [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) (GPL-3.0) dans `AirVita/third_party/`.
- **vita-ns-controller** : licence MIT ([`vita-ns-controller/LICENSE`](vita-ns-controller/LICENSE)), d'après [kyokuheishin/vita-ns-controller](https://github.com/kyokuheishin/vita-ns-controller). Modifications : émulation DualShock 4 Bluetooth (`protocol/ds4.c`), lecture des touches par le noyau, prise en charge d'AirVita, délais de reconnexion et journal horodaté.

Projet non affilié à Sony ni à Apple. PlayStation, PS Vita et DualShock sont des marques de Sony Interactive Entertainment ; AirPlay et macOS sont des marques d'Apple.
