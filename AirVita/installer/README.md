# Installer AirVita (application Mac)

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Un assistant qui fait **tout** à la place de l'utilisateur :

- trouve la PS Vita sur le Wi-Fi (serveur FTP de VitaShell) ;
- envoie et **installe AirVita** sur la Vita (sans toucher à VitaShell, grâce à sa commande FTP « PROM ») ;
- retire l'ancien **plugin manette Bluetooth** (versions 1.03 et antérieures) de la configuration de taiHEN s'il y est (avec une copie de sauvegarde `config_avant_airvita.txt`), puis le supprime ;
- envoie les **réglages** d'AirVita (nom de l'écran, son, recopie automatique, langue) ;
- installe et démarre l'**agent du Mac**, et ouvre le bon panneau de Réglages Système pour l'autoriser ;
- programme l'**adaptateur AirVita Pad** (ESP32-S3) branché en USB : manette + carte réseau, Wi-Fi de la box et Wi-Fi propre de la carte (pour jouer sans box) ; programme + réglages Wi-Fi, ou seulement les réglages Wi-Fi ;
- prépare le **jeu à distance** (Sunshine, Moonlight, ports de la box), encore expérimental.

L'utilisateur n'a besoin ni de VitaSDK, ni du Terminal, ni d'un client FTP : tout est compris dans l'application.

Prérequis : macOS 13 Ventura ou plus récent, et une PS Vita modifiée avec VitaShell (détails dans [la page d'AirVita](../README.md#prérequis-minimums)).

**Langue** : sélecteur **Français | English** en bas de la colonne de gauche, utilisable à tout moment. La première fois, l'assistant prend la langue de macOS. Le choix est aussi envoyé à la Vita (`lang=` dans `config.txt`, avec les réglages) et à l'agent du Mac (`lang.txt`, pour ses fenêtres). Sur la Vita, le bouton **FR | EN** du menu change la langue d'AirVita à tout moment.

## Fabriquer l'application (toi, une fois par version)

Le script commence par une étape **0/7 Dépendances** qui vérifie et installe ce qui manque :

- les outils de développement d'Apple (il lance `xcode-select --install`, puis demande de relancer le script une fois l'installation finie) ;
- `cmake`, avec Homebrew s'il est présent (sinon : liens vers https://brew.sh et https://cmake.org/download/) ;
- **VitaSDK** dans `$VITASDK` (`/usr/local/vitasdk` par défaut) : le script propose de l'installer avec le `bootstrap-vitasdk.sh` officiel de vdpm (il peut demander ton mot de passe). S'il ne peut pas le faire (refus, dossier déjà présent mais incomplet, échec du téléchargement), il s'arrête et renvoie vers https://vitasdk.org ;
- les paquets VitaSDK : taihen, zlib, libpng, libvita2d, openssl-1.1.1, curl, expat, lame, mpg123, ffmpeg, installés avec `vdpm` s'ils manquent. Une ancienne OpenSSL 1.0.2 est remplacée par la 1.1.1.

`DEPS=OFF bash make_release.sh` vérifie seulement, sans rien installer.

```sh
cd ~/airplayvita/AirVita/installer
bash make_release.sh
```

Le script compile le plugin, AirVita, le plugin pour Moonlight, le programme de l'adaptateur ESP32-S3 (compilé avec ESP-IDF 5.3 si `IDF_PATH` est défini, sinon l'image précompilée `esp32-pad/adapter/prebuilt/airvita_pad.bin` ; `esptool` vient d'une installation Arduino ESP32 s'il y en a une, sinon il est téléchargé chez Espressif dans `installer/.tools`), l'agent (Intel + Apple Silicon), la manette virtuelle du Mac `AirVita Pad.app` (voir plus bas) et l'assistant, puis produit :

- `dist/Installer AirVita.app`
- `dist/Installer-AirVita-<version>.zip` ← le fichier à partager

Les messages du script suivent la langue de macOS (`AIRVITA_LANG=fr` ou `AIRVITA_LANG=en` pour la forcer).

**Manette virtuelle du Mac (`AirVita Pad.app`)** : elle est incluse seulement avec un certificat Developer ID et le profil d'approvisionnement de l'identifiant `com.airvita.vpad` qui porte l'autorisation Virtual HID d'Apple, posé dans `mac-agent/airvita-vpad.provisionprofile` (ou indiqué par `VPAD_PROFILE`). Ce fichier n'est pas dans le dépôt ; sur GitHub Actions, il vient du secret `VPAD_PROVISION_PROFILE` (base64). Le paquet est placé dans `Installer AirVita.app/Contents/Helpers/` et copié par l'assistant à côté de l'agent. `VPAD=OFF` pour s'en passer, `VPAD=ON` sans profil pour une version ad hoc (Mac avec SIP désactivé seulement).

Options : `DS4=OFF bash make_release.sh` pour un plugin « Pro Controller » au lieu de « manette PS4 », `KERNEL_INPUT=OFF` pour désactiver la manette hors d'AirVita, `PAD_FIRMWARE=OFF` pour ne pas compiler le programme de l'adaptateur (l'étape « Adaptateur AirVita Pad » l'indique alors).

## Utilisation (n'importe qui)

1. Décompresser le .zip, glisser **Installer AirVita** dans Applications, l'ouvrir.
2. Suivre les étapes : Vita (VitaShell, bouton SELECT, puis « Installer sur la Vita »), Mac (« Installer l'agent », puis l'autoriser), Réglages, Adaptateur AirVita Pad (si tu as la carte), À distance.
3. Redémarrer la Vita et lancer AirVita.

### Premier lancement : avertissement de macOS

L'application n'est pas signée par un développeur enregistré chez Apple, donc macOS bloque la première ouverture d'une application téléchargée :

- **macOS 15 et plus** : ouvrir l'application une fois (message d'avertissement), puis Réglages Système > Confidentialité et sécurité > en bas, **Ouvrir quand même**.
- **macOS 13–14** : clic droit (ou ctrl-clic) sur l'application > **Ouvrir** > Ouvrir.

Pour supprimer cet avertissement, il faudrait signer et faire « notariser » l'application avec un compte Apple Developer (99 $ par an).
