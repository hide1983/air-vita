# Installer AirVita (application Mac)

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Un assistant qui fait **tout** à la place de l'utilisateur :

- trouve la PS Vita sur le Wi-Fi (serveur FTP de VitaShell) ;
- envoie et **installe AirVita** sur la Vita (sans toucher à VitaShell, grâce à sa commande FTP « PROM ») ;
- copie le **plugin manette** et l'ajoute à la configuration de taiHEN (avec une copie de sauvegarde `config_avant_airvita.txt`) ;
- envoie les **réglages** d'AirVita (nom de l'écran, son, manette Bluetooth ou Wi-Fi, recopie automatique) ;
- installe et démarre l'**agent du Mac**, et ouvre le bon panneau de Réglages Système pour l'autoriser ;
- programme l'**adaptateur manette Wi-Fi** (ESP32-S3) branché en USB : programme + Wi-Fi, ou seulement le Wi-Fi ;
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

Le script compile le plugin, AirVita, le plugin pour Moonlight, le programme de l'adaptateur ESP32-S3 (avec `arduino-cli`, téléchargé dans `installer/.tools` s'il n'est pas installé, puis le support ESP32 d'Arduino : environ 1 Go et quelques minutes la première fois), l'agent (Intel + Apple Silicon) et l'assistant, puis produit :

- `dist/Installer AirVita.app`
- `dist/Installer-AirVita-<version>.zip` ← le fichier à partager

Les messages du script suivent la langue de macOS (`AIRVITA_LANG=fr` ou `AIRVITA_LANG=en` pour la forcer).

Options : `DS4=OFF bash make_release.sh` pour un plugin « Pro Controller » au lieu de « manette PS4 », `KERNEL_INPUT=OFF` pour désactiver la manette hors d'AirVita, `PAD_FIRMWARE=OFF` pour ne pas compiler le programme de l'adaptateur (l'étape « Manette Wi-Fi » l'indique alors).

## Utilisation (n'importe qui)

1. Décompresser le .zip, glisser **Installer AirVita** dans Applications, l'ouvrir.
2. Suivre les étapes : Vita (VitaShell, bouton SELECT, puis « Installer sur la Vita »), Mac (« Installer l'agent », puis l'autoriser), Réglages, Manette Wi-Fi (si tu as l'adaptateur), À distance.
3. Redémarrer la Vita et lancer AirVita.

### Premier lancement : avertissement de macOS

L'application n'est pas signée par un développeur enregistré chez Apple, donc macOS bloque la première ouverture d'une application téléchargée :

- **macOS 15 et plus** : ouvrir l'application une fois (message d'avertissement), puis Réglages Système > Confidentialité et sécurité > en bas, **Ouvrir quand même**.
- **macOS 13–14** : clic droit (ou ctrl-clic) sur l'application > **Ouvrir** > Ouvrir.

Pour supprimer cet avertissement, il faudrait signer et faire « notariser » l'application avec un compte Apple Developer (99 $ par an).
