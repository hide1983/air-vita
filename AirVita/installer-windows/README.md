# AirVita pour Windows (assistant d'installation)

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Un programme d'installation `AirVita-<version>-Windows-Setup.exe` qui pose l'**Assistant AirVita** sur le PC (menu Démarrer + Bureau, sans droits administrateur). L'assistant fait, sans commande à taper :

- **PS Vita** : trouve la Vita sur le Wi-Fi (écran FTP de VitaShell), envoie et **installe AirVita** (commande FTP « PROM » de VitaShell), retire l'ancien **plugin manette Bluetooth** (1.03 et antérieures, avec sauvegarde `config_avant_airvita.txt`), envoie les **réglages** (nom de l'écran, son, langue) ;
- **Manette Wi-Fi** : programme l'**adaptateur AirVita Pad** (ESP32-S3) branché en USB avec `esptool` (inclus) : programme complet ou seulement les réglages Wi-Fi ; Wi-Fi de la box trouvés par `netsh wlan`, mot de passe enregistré dans Windows ; Wi-Fi propre de la carte (sans box) ; recherche de l'adaptateur sur le réseau, puis réglage `pad=wifi` sur la Vita ; journal de la carte (UDP 47822) ;
- **Jeux du PC** : prépare le client Moonlight intégré d'AirVita pour **Sunshine** sur ce PC (adresse du PC à la maison, adresse de la box à distance, qualité, `stream_gamepad=1`), active l'**UPnP** de Sunshine (demande l'autorisation administrateur, sauvegarde `sunshine.conf.avant-airvita`), **appaire** la Vita en tapant son code dans Sunshine (`/api/pin`), installe en option l'appli Vita Moonlight (secours).

**Langue** : boutons **Français | English** en bas à gauche, à tout moment ; la première fois, la langue de Windows. Le choix est aussi envoyé à la Vita (`lang=`).

Prérequis : Windows 10 (64 bits) ou 11, une PS Vita modifiée avec VitaShell. Rien d'autre à installer (le runtime .NET est inclus dans l'exe).

## Différences avec la version Mac

| | Mac | Windows |
|---|---|---|
| Recopie de l'écran de l'ordinateur (AirPlay) | oui | **non** : Windows ne sait pas émettre en AirPlay. Un iPhone / iPad peut toujours recopier son écran sur la Vita. |
| Agent (applis, plein écran, démarrer la recopie depuis la Vita) | oui | non |
| Manette (adaptateur ESP32-S3) | oui | oui (manette PS4 filaire, reconnue par Windows) |
| Jeux de l'ordinateur sur la Vita | Sunshine + Moonlight intégré, touches par l'adaptateur | Sunshine + Moonlight intégré, **touches directement par Sunshine** (manette virtuelle ViGEmBus de Sunshine) |
| Code d'appairage Sunshine | tapé par l'agent | tapé par l'assistant (étape 5 « Jeux du PC »), ou à la main dans Sunshine > PIN |

Sous Windows, il n'y a pas d'agent pour trouver le PC : l'assistant écrit son adresse dans `mac_ip=` (adresse « Maison » du client Moonlight). Si l'adresse du PC change (DHCP), refaire « Préparer la Vita pour les jeux du PC », ou réserver l'adresse dans la box.

## Fichiers installés

`%LOCALAPPDATA%\Programs\AirVita\` : `AirVitaAssistant.exe`, `AirVita.vpk`, `airvita_pad.bin` (programme de l'adaptateur), `esptool\esptool.exe` (Espressif, GPL-2.0), `LICENSE.txt`, `README.txt`, `Uninstall.exe`. Champs retenus par l'assistant : `%APPDATA%\AirVita\assistant.json` (jamais de mot de passe Wi-Fi ni Sunshine). Désinstallation : Paramètres > Applications.

## Fabriquer le programme d'installation

**Par GitHub Actions (recommandé)** :

- à chaque version publiée, `release.yml` (tâche `windows`) le fabrique à partir des fichiers de la tâche macOS et l'ajoute à la version, avec `SHA256SUMS-windows.txt` et une attestation de provenance ;
- pour une version déjà publiée : onglet *Actions* > **Windows installer** > *Run workflow*, donner l'étiquette (`v1.09`), cocher *attach* pour l'ajouter à la version.

**À la main** (Windows, macOS ou Linux, avec le SDK .NET 8 et NSIS) :

```powershell
# dossier payload : AirVita.vpk + Installer-AirVita-<version>.zip de la même version (pour le programme de l'adaptateur)
pwsh AirVita/installer-windows/build.ps1 -Payload payload
```

Le script : version lue dans `AirVita/CMakeLists.txt`, `dotnet publish` (un seul exe autonome, win-x64), programme de l'adaptateur pris dans le zip macOS (sinon `esp32-pad/adapter/prebuilt/airvita_pad.bin`), `esptool` v4.8.1 téléchargé chez Espressif (même version que `make_release.sh`), puis `makensis setup.nsi` → `dist/AirVita-<version>-Windows-Setup.exe` + `SHA256SUMS-windows.txt`.

Le programme d'installation n'est pas signé (pas de certificat Windows) : Windows SmartScreen peut afficher « Windows a protégé votre ordinateur » → **Informations complémentaires** > **Exécuter quand même**. La provenance se vérifie avec `gh attestation verify AirVita-<version>-Windows-Setup.exe -R hide1983/air-vita`.

## Sources

| Fichier | Rôle |
|---|---|
| `src/MainForm.cs` | fenêtre et étapes (Bienvenue, PS Vita, Manette Wi-Fi, Jeux du PC, Terminé) |
| `src/VitaFtp.cs` | client FTP pour ftpvita (PASV, STOR/RETR, PROM), recherche de la Vita, `config.txt` d'AirVita et de taiHEN |
| `src/PadFlasher.cs` | adaptateur : secteur `avcfg` (AVCFG02 + CRC-32), ports COM, esptool, découverte UDP 47821, journal UDP 47822 ; Wi-Fi par `netsh wlan` |
| `src/Sunshine.cs` | Sunshine : UPnP (`--sunshine-upnp` relancé en administrateur), appairage `/api/pin`, adresse Internet, préréglages de qualité |
| `src/Lang.cs` | français / anglais, champs retenus |
| `setup.nsi` | programme d'installation NSIS (français / anglais, par utilisateur) |
| `build.ps1` | fabrique le tout |

## État des tests

Compilé et empaqueté ; client FTP, secteur Wi-Fi (CRC identique à la version Mac), lecture de `netsh` (sorties française et anglaise) et réglages vérifiés hors Windows. **Pas encore testé sur un vrai PC Windows** avec la Vita, l'adaptateur et Sunshine.
