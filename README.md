# Lazo

Lazo permite usar el mismo mouse y teclado en dos PC con Windows, compartir texto y copiar archivos o carpetas entre ellas.

Está escrito en C++ nativo para Windows x64 y no necesita bibliotecas externas.

## Funciones

- Control de una PC Secundaria al cruzar el borde de la pantalla.
- Retorno automático a la Principal al cruzar el borde en sentido contrario.
- Portapapeles de texto compartido.
- Archivos y carpetas bajo demanda: se descargan al pegar, con el progreso nativo del Explorador.
- Reconexión automática, bandeja del sistema y configuración persistente.
- Prioridad para mouse y teclado durante las transferencias.

## Requisitos para compilar

- Windows 10 u 11 de 64 bits.
- Visual Studio 2022 Build Tools con la carga **Desarrollo de escritorio con C++**.
- Windows SDK.
- CMake 3.24 o posterior.

## Compilar

Abre PowerShell o el símbolo del sistema en la carpeta del proyecto:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

El ejecutable quedará en:

```text
build/bin/Release/Lazo-0.7.0.exe
```

El runtime de C++ está incluido en el ejecutable.

## Usar

1. Copia el ejecutable en ambas PC.
2. En la PC que tiene el mouse y teclado:
   - Selecciona **Principal**.
   - Indica si la otra pantalla está a la **Izquierda** o **Derecha**.
   - Escribe un puerto entre `1024` y `65535`.
3. En la otra PC:
   - Selecciona **Secundaria**.
   - Escribe la IP de la Principal y el mismo puerto.
4. Pulsa **Iniciar** en ambas PC.
5. Cruza el borde para controlar la Secundaria. Cruza de vuelta para regresar a la Principal.
6. Usa `Ctrl+Alt+Esc` si necesitas recuperar el control inmediatamente.

Si Windows Firewall lo solicita, permite Lazo únicamente en tu red privada de confianza.

### Portapapeles y archivos

Copia texto, archivos o carpetas normalmente en una PC y pégalos con `Ctrl+V` en la otra. Los archivos no se envían hasta que inicias el pegado.

Al cerrar la ventana, Lazo sigue funcionando en la bandeja. Para cerrarlo por completo, usa **Salir** en el menú del icono.

La configuración se guarda en `lazo_native.ini`, junto al ejecutable. Ese archivo es local y no se incluye en Git.

## Licencia

Este proyecto se distribuye bajo la licencia MIT. Consulta [LICENSE](LICENSE).
