# Decks

[![Build](https://github.com/thecrateapp/crate-decks/actions/workflows/develop.yml/badge.svg?branch=main)](https://github.com/thecrateapp/crate-decks/actions/workflows/develop.yml?query=branch%3Amain)

Decks es un programa de DJ de escritorio que usa un servidor Crate como biblioteca y cerebro: biblioteca remota, análisis de Crate, recomendaciones y Smart Mix en los decks.

Es un repositorio independiente basado en el código de [Mixxx](https://mixxx.org).

- **Qué y por qué:** [diseño](docs/plans/2026-11-02-crate-decks-design.md).
- **Cómo y en qué orden:** [plan de implementación](docs/plans/2026-11-02-crate-decks-implementation-plan.md).
- **Reglas de trabajo:** [AGENTS.md](AGENTS.md).

## Relación con Mixxx

- **Origen:** Mixxx `main` en `bc49961` (2.7-alpha). Decks es un fork duro: no sigue a Mixxx ni hace merges de sus versiones (Diego, 2026-11-19). El remoto `upstream` solo sirve para traer con cherry-pick arreglos concretos que nos resuelvan algo: [docs/mixxx-merges.md](docs/mixxx-merges.md).
- **Una sola dirección:** no se envía nada a Mixxx (ni PRs, ni issues, ni comentarios). Los fallos de Mixxx que encontremos se arreglan aquí.
- **Ficheros de Mixxx que cambiamos:** [CRATE_PATCHES.md](CRATE_PATCHES.md).
- **Licencia:** GPL-2.0-or-later, como Mixxx ([LICENSE](LICENSE)). Decks se distribuye con su código fuente, y el código de Crate que se compila en Decks también es GPL. El servidor Crate no queda afectado: habla con Decks por HTTP.
- **Créditos:** Mixxx es obra de sus contribuidores. Se conservan los avisos de copyright y los créditos de Mixxx en *About*. El nombre y los logos de Mixxx no se usan en el producto, salvo en los créditos.
- **Fuentes:** Roboto, Bricolage Grotesque y JetBrains Mono, las del admin de Crate, bajo SIL OFL 1.1 (`res/fonts/*.OFL.txt`).
- **Iconos:** Solar Icons Set de 480 Design, bajo CC BY 4.0, extraídos del paquete `@solar-icons/react` (MIT). Licencias y atribución en `tools/crate-design/svg/solar/`.
- **ONNX Runtime:** de Microsoft, bajo licencia MIT, para separar stems en local. Cada paquete lleva un build de los paquetes NuGet de Microsoft, fijado por versión y SHA-256 en `tools/crate-stems/fetch_onnxruntime.py`: el de CPU 1.31.1 en la AppImage, el `.deb` y el DMG de Apple silicon (1.23.2 en el de Intel, la última con build para macOS x86_64), y el de DirectML 1.24.4 en el MSI (el último). Ningún runtime de GPU propietario va en un paquete: en macOS usa CoreML (y WebGPU sobre Metal en Apple silicon), que son frameworks del sistema. En Linux, si el sistema ya tiene CUDA 13 y cuDNN 9, Decks descarga una vez la librería del provider CUDA de ONNX Runtime (MIT, del paquete NuGet `Microsoft.ML.OnnxRuntime.Gpu.Linux`) a su carpeta de datos, sin preguntar, y separa en la GPU; en Windows, `DirectML.dll` (del paquete NuGet `Microsoft.AI.DirectML`) se descarga después de una pregunta con su tamaño, la misma del modelo. Si una descarga falla, separa en la CPU (plan de stems, ST4.PR4). Su `LICENSE` y sus `ThirdPartyNotices.txt` se instalan junto a las demás licencias (`onnxruntime/`), y *About* lo acredita. Decks lo carga en tiempo de ejecución la primera vez que hace falta, no lo enlaza: un equipo donde no carga (un macOS anterior al mínimo de la librería, 14 en Apple silicon y 13.4 en Intel) arranca igual, sin separación local. El modelo `htdemucs` no va en el paquete: se descarga la primera vez, después de preguntar.

## Fallos y sugerencias

Se reportan en este repositorio, nunca en el de Mixxx.

## Compilar

Dependencias, compilación y tests: [AGENTS.md §7](AGENTS.md). Estilo de código y detalles de compilación de Mixxx: [CONTRIBUTING.md](CONTRIBUTING.md).

El ejecutable es `crate-decks`. En Linux guarda los ajustes en `~/.cratedecks/` (o en la carpeta que se le pase con `--settingsPath`): `crate-decks.cfg`, la biblioteca `crate-decks.sqlite` y el log `crate-decks.log`. Nunca lee ni migra los ajustes de un Mixxx instalado. Un perfil de un build anterior al 2026-11-12 conserva sus datos si se renombran `mixxx.cfg`, `mixxxdb.sqlite` y `mixxx.log` a esos nombres.

La aplicación se llamaba Crate Decks hasta el 2026-11-15 (decisión de Diego). Los nombres técnicos no cambian: el ejecutable `crate-decks`, el app id y el `.desktop` `app.cratemusic.decks`, la carpeta `~/.cratedecks/`, la organización `Crate` y el dominio `cratemusic.app`, el repositorio y el paquete `crate-decks`. Las carpetas que Qt nombra con la aplicación conservan también el nombre antiguo (`crate::kDataFolderName`): la caché de audio en `~/.cache/Crate/Crate Decks/` y, en Windows y macOS, la carpeta de ajustes en `<datos>/Crate/Crate Decks/`. Así nadie pierde datos con el cambio de nombre.

En macOS, sin `--settingsPath`, la carpeta de ajustes es siempre la del contenedor del sandbox del bundle id `app.cratemusic.decks`: `~/Library/Containers/app.cratemusic.decks/Data/Library/Application Support/Crate/Crate Decks/`, con sandbox o sin él (`crate::macosSettingsPath()`). Nunca la de Mixxx (`org.mixxx.mixxx`), y no se migra nada.

## Versión

- **Tags:** los de Decks son `decks-vX.Y.Z`, y los crea Diego (AGENTS.md §2). El build solo mira esos (`git describe --match 'decks-v*'`); los tags de Mixxx que trae la historia no cuentan.
- **Versión del build:** desde un tag, la del tag (`1.0.0-beta`, o `1.0.0-beta-5-g<commit>` cinco commits después). Sin ningún tag, la versión de producto (`crate::kApplicationVersion`, `1.0.0-beta` desde el 2026-11-30) más el commit: `1.0.0-beta-dev+g<commit>`. El `.deb` ordena las versiones como se construyen (`1.0.0~beta~dev+g…` < `1.0.0~beta` < `1.0.0~beta+r5+g…` < `1.0.0`), y el MSI y el bundle de macOS solo llevan la parte numérica (`1.0.0`). Con cambios sin commit se añade `-modified`.
- **Dónde se ve:** en el nombre de la AppImage y de los paquetes, en `--version` y en *About*. La versión de Mixxx de la base solo sale en *About* ("based on Mixxx 2.7.0-alpha"), y `crate-decks.cfg` guarda la de la base como versión de los ajustes.
- **Aviso de versión nueva** (F9.PR4): al arrancar, como mucho una vez al día, Decks pregunta a `api.github.com` por la última release de este repositorio y, si su tag es más nuevo que el build, muestra un aviso con el enlace. No descarga ni instala nada. Se apaga en *Preferences · Crate · This computer*.
- **Notas de release:** `docs/releases/decks-vX.Y.Z.md`, que los workflows de release usan como cuerpo de la release en borrador.

## CI

Cada push y cada PR ejecutan `.github/workflows/develop.yml`, que llama a:

- **`crate-decks-build.yml`** (solo Linux):
  - **Ubuntu 24.04:** build, todos los tests de `mixxx-test` con `ctest`, sin excluir ninguno, y el `.deb` (`cpack -G DEB`, con `packaging/deb/`). El `.deb` se instala junto al paquete `mixxx` de Ubuntu: el job falla si comparten algún fichero, si el paquete declara `Replaces`, `Conflicts`, `Breaks` o `Provides`, o si alguna ruta instalada nombra a Mixxx. Después arranca con `--smoke-test`, y `mixxx --version` sigue funcionando.
  - **AppImage x86_64:** se construye en Ubuntu 22.04, como la de Mixxx, para que funcione en más distribuciones, y arranca con `--version` y con `--smoke-test`.
  - Los dos paquetes se descargan como artefactos del workflow (14 días).
- **`crate-decks-release-linux.yml`:** con un tag `decks-vX.Y.Z` llama a `crate-decks-build.yml`, comprueba que la AppImage y el `.deb` llevan la versión del tag, escribe `SHA256SUMS-linux.txt` y los adjunta a una release en borrador con las notas de `docs/releases/<tag>.md`. Diego la publica (G6). En un PR que cambia el workflow llega solo al artefacto `decks-linux-release`.
- **`pre-commit.yml`:** en los PRs, los hooks de `.pre-commit-config.yaml` sobre los ficheros cambiados; clang-format, solo sobre las líneas cambiadas. codespell no revisa los documentos en español y markdownlint no revisa `docs/plans/`, porque los reescribiría.
- **`checks.yml`:** clazy, clang-tidy y cobertura.
- **`crate-decks-release-macos.yml`** (no lo llama `develop.yml`): en los PRs que tocan el empaquetado de macOS, a mano y en los tags `decks-v*`. Construye un DMG firmado ad hoc por arquitectura (arm64 en `macos-15`, x86_64 en `macos-15-intel`), con el entorno de Mixxx de `tools/macos_release_buildenv.sh` en caché. En otro runner limpio abre el DMG, revisa `Info.plist`, la firma, la arquitectura, las librerías y la versión, y arranca `Decks.app` sin `--settingsPath` con los ajustes de un Mixxx en su sitio, que no puede tocar, y después con `--smoke-test`. Los DMG son artefactos del workflow (14 días); solo en un tag se suben, con `SHA256SUMS-macos.txt`, a la release en borrador del tag cuando el workflow de Linux, el único que la crea, la ha creado. El aviso de Gatekeeper para las notas de la release está en [docs/releases/macos-gatekeeper.md](docs/releases/macos-gatekeeper.md).

Lo mismo en local:

```shell
ctest --test-dir build --timeout 45             # tests como en el CI, un proceso por test
pre-commit run --from-ref main --to-ref HEAD   # hooks sobre lo cambiado desde main
```

`pre-commit` aplica los arreglos de los hooks, también el `fix: true` de `.markdownlint-cli2.yaml` (markdownlint-cli2 0.23 no tiene `--no-fix`): revisa el diff antes de hacer commit.

**`--smoke-test`** (`src/crate/smoketest.h`): con `--settingsPath` a una carpeta nueva, Decks arranca entero, cierra los diálogos del arranque (un runner no tiene OpenGL ni tarjeta de sonido), se cierra a los 2 s de inicializar la ventana y sale con 0 solo si la carpeta tiene `crate-decks.cfg`, `crate-decks.sqlite` y `crate-decks.log`. En local:

```shell
QT_QPA_PLATFORM=offscreen build/crate-decks --smoke-test --settingsPath "$(mktemp -d)"
```

La AppImage del CI necesita el entorno de Mixxx de `tools/appimage_release_buildenv.sh`, con su Qt estática. Con las librerías del sistema, `cpack -G AppImage` sirve para revisar el empaquetado (`.desktop`, icono y ejecutable), pero esa AppImage no arranca: no lleva los plugins de plataforma de Qt.

## Windows

- **Instalador:** un MSI x64 sin firmar, `crate-decks-<versión>-amd64.msi`, que construye `.github/workflows/crate-decks-release-windows.yml` (F9.PR3) con WiX y CPack. Corre en los PRs que tocan código C++, el build o el empaquetado de Windows (`src/**`, `CMakeLists.txt`, `cmake/**`, `packaging/wix/**`), en cada push a `main` (para detectar pronto lo que rompe MSVC) y a mano (*Run workflow*), y el MSI queda como artefacto del workflow. Con un tag `decks-vX.Y.Z`, además, espera a que el workflow de Linux cree la release en borrador, el único que la crea, y le adjunta el MSI y `SHA256SUMS-windows.txt` (publicarla es cosa de Diego, G6).
- **Qué instala:** `C:\Program Files\Crate\Decks\crate-decks.exe`, para todos los usuarios, con la entrada "Decks" en el menú Inicio y en el escritorio, y "Decks" de "Crate" en *Aplicaciones instaladas*. No se asocia a ningún tipo de fichero. Su código de actualización es propio (`77AD9D1D-F398-48E0-ADC2-9E337DE76B1C`) y no cambia nunca: un MSI nuevo actualiza el Decks instalado y nunca toca un Mixxx instalado.
- **Ajustes:** en `%LOCALAPPDATA%\Crate\Crate Decks\` (`crate-decks.cfg`, `crate-decks.sqlite`, `crate-decks.log`). Nunca lee ni migra `%LOCALAPPDATA%\Mixxx\`. Desinstalar Decks no borra los ajustes.
- **SmartScreen:** el MSI no está firmado, así que Windows avisa al abrirlo ("Windows protegió su PC"). Para instalarlo: *Más información* → *Ejecutar de todas formas*. Si el navegador lo marca como descargado de Internet, también se puede quitar la marca en *Propiedades* → *Desbloquear*. Con una firma de código el aviso desaparece (o se reduce mientras la firma gana reputación); hoy no hay ninguna.
- **Qué comprueba el CI:** además del build, en un runner limpio con Mixxx 2.5.6 instalado y unos ajustes de Mixxx: la identidad del MSI (nombre, fabricante, código de actualización, sin asociaciones), la instalación (carpeta, accesos directos, *Aplicaciones instaladas*, información de versión del ejecutable y que nada instalado se llame como Mixxx), `--version`, `--smoke-test` sobre una carpeta desechable, un primer arranque con la carpeta de ajustes por defecto y la desinstalación. Mixxx y sus ajustes tienen que quedar intactos. Una captura del primer arranque queda en el artefacto `windows-install-logs`.

## Tests

En la máquina de desarrollo (CachyOS, Qt 6.12), `build/mixxx-test` falla en tests que en el CI pasan:

| Test | Causa |
| --- | --- |
| `ControllerScriptEngineLegacyTimerTest.beginTimer_singleShot{BindFunction,ArrowFunction,BindFunctionInClass,ArrowFunctionInClass}` | Qt 6.12; el CI usa la Qt 6.4 de Ubuntu 24.04 |
| `TrackMetadataExportTest.keepWithespaceKey` | Solo cuando todos los tests van en un proceso; con `ctest` pasa |
| `QmlSkins/QmlStartupSmokeTest.Starts/NewUi` | Violación de segmento solo con todos los tests en un proceso; tumba el resto de la batería. Para pasarla entera: `build/mixxx-test --gtest_filter='-QmlSkins/QmlStartupSmokeTest.Starts/NewUi'` |
| `CrateSkinLoadTest.*` (20), `CrateBrandVisibleTest.NoMixxxAnywhere` y `CrateBrandTest.NoLinkLeadsToMixxx`, solo en `build-asserts/` (`make test-asserts`) | `DEBUG_ASSERT(!m_path.isEmpty())` en `PixmapSource::getPath()`: el `qDebug()` de `WSliderComposed::setHandlePixmap()` (Mixxx) lee la ruta de un `SliderComposed` sin `<Handle>`, como los carriles de medidores de `toolbar.xml` y `mixer_vu.xml`. En el job de cobertura del CI (Debug, Qt 6.4) pasan; no está claro por qué. Pendiente de decidir el arreglo |

Cualquier otro fallo es nuevo.
