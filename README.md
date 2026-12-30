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
build/bin/Release/Lazo-0.7.5.exe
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

Si Windows Firewall lo solicita, permite Lazo únicamente en tu red privada de confianza. El protocolo actual no autentica a la otra PC ni cifra los datos. Evita las redes públicas y la redirección de puertos del router.

### Movimiento por UDP en IPv4

Usa 0.7.5 en ambas PC y deja **IPv6 local** desmarcado. Cuando la conexión esté lista, en **Actividad** debería aparecer **Mouse: UDP**. Lazo usa el mismo número de puerto de la Principal para TCP y UDP. Si el canal UDP no responde o la otra PC usa una versión anterior a 0.7.3, el movimiento continúa por TCP de forma automática.

Las posiciones viajan por UDP mientras el canal responde. Los clics, la rueda, las teclas, el portapapeles y los archivos viajan por TCP. Al detener el mouse y antes de un clic, Lazo también envía la posición final por TCP. Cada sesión genera una clave para verificar los datagramas; como se intercambia por la conexión TCP existente, sigue siendo necesario usar una red de confianza.

Desde 0.7.4 la Secundaria aplica el mouse y el teclado en un hilo propio. Puede seguir recibiendo y aplicando entradas mientras su ventana atiende el portapapeles u otras tareas. No hace falta instalar un servicio ni ejecutar Lazo como administrador.

### Conexión IPv6 local (opcional)

La configuración predeterminada sigue usando IPv4. Para comparar ambas opciones en una misma red:

1. Detén la sesión en ambos equipos. En la **Principal**, marca **IPv6 local** y pulsa **Iniciar**.
2. En la **Secundaria**, escribe la dirección `fe80::…` que muestra la Principal, sin corchetes y sin agregar el puerto. Usa el mismo puerto en su campo habitual y pulsa **Iniciar**.
3. Comprueba que **Actividad** muestre **IPv6**. Para volver a IPv4, desmarca la opción en la Principal y restaura la dirección IPv4 en la Secundaria.

Cada PC elige su propia interfaz de red. Lazo prefiere Wi-Fi o Ethernet con puerta de enlace y escucha solo en la dirección de enlace local seleccionada al usar IPv6. Ambas PC deben estar en el mismo enlace. Si hay varias interfaces, la Secundaria admite un sufijo de zona como `%11` con el índice de su propia interfaz.

### Portapapeles y archivos

Copia texto, archivos o carpetas normalmente en una PC y pégalos con `Ctrl+V` en la otra. Al copiar archivos se comparte la lista. El contenido se envía cuando el Explorador u otra aplicación solicita leerlo.

Puedes pegar la misma selección varias veces mientras siga en el portapapeles y los originales estén disponibles. Espera a que termine el pegado antes de copiar otra cosa: reemplazar la selección cancela las solicitudes anteriores. Si interrumpes una lectura, Lazo cierra el archivo de origen tras 500 ms sin nuevas solicitudes.

Al cerrar la ventana, Lazo sigue funcionando en la bandeja. Para cerrarlo por completo, usa **Salir** en el menú del icono.

La configuración se guarda en `lazo_native.ini`, junto al ejecutable. Ese archivo es local y no se incluye en Git.

### Diagnosticar el retraso

En **Actividad**, **Mouse: UDP** indica la última medición de ida y vuelta por UDP. **TCP** mide cuánto tarda un mensaje de Lazo en ir a la otra PC y volver por TCP, incluidas las esperas de envío y procesamiento. **Máx. TCP** es el mayor valor de las últimas 10 muestras. El tiempo que Windows tarda en dibujar el cursor queda fuera de estas mediciones.

1. Actualiza ambas PC. Usa **Salir** en el icono de la bandeja antes de abrir la nueva versión en la misma carpeta.
2. Mueve el mouse y arrastra una ventana durante al menos dos minutos sin transferir archivos. Observa si los tirones coinciden con subidas del ping o un cambio de **Mouse: UDP** a **Mouse: TCP**.
3. Repite durante una copia de archivos. Los datos que ya se están enviando por TCP pueden retrasar los clics, la rueda, el teclado y el movimiento posterior a esos eventos.

Al pulsar **Detener** o **Salir**, cada PC guarda las últimas 120 muestras de la sesión en `lazo_latencia.csv`, junto al ejecutable, si tiene permiso de escritura. El archivo reemplaza el informe anterior y contiene la hora de recepción de la muestra, el rol, la versión de IP, las estadísticas de TCP y UDP y la espera de la ventana. La Secundaria mide además la espera de la entrada remota, la duración de `SendInput` y cuántas entradas rechazó Windows. Los tiempos están en microsegundos (1.000 µs = 1 ms). Se excluyen las IP, las teclas, las posiciones y el contenido del portapapeles.

[Análisis de latencia y comparación con Mouse Without Borders](docs/latencia.md)

### Pruebas locales para desarrolladores

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DLAZO_BUILD_TESTS=ON
cmake --build build --config Release --target LazoNetworkTest LazoInputTest LazoRemoteInputTest LazoFileTransferTest
ctest --test-dir build -C Release -V
```

`LazoNetworkTest` y `LazoNetworkIPv6` usan `127.0.0.1` y `::1` con puertos temporales. Simulan un receptor bloqueado durante 2,5 segundos y comprueban el límite de posiciones pendientes, la recuperación, el orden de los eventos, las dimensiones de la pantalla de destino y el envío simultáneo de un bloque de archivo.

`LazoUdpMouse` usa IPv4 local y mantiene incompleto un mensaje TCP durante 2,5 segundos para comprobar que las posiciones UDP siguen llegando. También comprueba la negociación entre dos instancias y el orden de los movimientos al arrastrar.

`LazoUdpSender` interrumpe la lectura de TCP durante una transferencia de 8 MiB y verifica el paso entre TCP y UDP al perder y recuperar las respuestas UDP. Para prolongar la prueba a 30 ciclos, ejecuta `build\Release\LazoNetworkTest.exe --stress`.

`LazoInputTest` requiere una sesión de escritorio de Windows. Inicia y detiene cinco veces la captura con la red desconectada. Verifica que el hilo responda sin depender de la ventana principal y que libere el registro de Raw Input al terminar. No guarda, transmite ni simula entradas.

`LazoRemoteInputTest` sustituye `SendInput` por una función de prueba. Comprueba la entrega durante 11 segundos sin procesar mensajes de ventana y simula una llamada lenta para verificar el orden, la agrupación del movimiento, los contadores y la liberación de teclas y botones.

`LazoFileTransferTest` usa un archivo temporal y dos extremos en `127.0.0.1`. Comprueba dos pegados completos, la lectura del final de archivo, el movimiento posterior, el cierre por inactividad, la cancelación y la sustitución de una selección. Usa objetos OLE de prueba y deja intacto el portapapeles de Windows.

## Licencia

Este proyecto se distribuye bajo la licencia MIT. Consulta [LICENSE](LICENSE).
