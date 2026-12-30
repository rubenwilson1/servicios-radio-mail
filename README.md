# Servicios de Radio Mail

Gestor de correo propio, accesible con NVDA, multicuenta y multiservidor. Hecho en C++ con la API de
Windows, un solo proceso (nada de Electron ni procesos hijos como Thunderbird), controles nativos para
que el lector de pantalla los lea sin trucos.

Estado: primer bloque en construcción. Hay motor de correo (IMAP, SMTP, MIME) con pruebas, y la ventana
con carpetas, lista de mensajes, lectura, redacción, envío, envío programado, aviso de correo nuevo e
icono en la bandeja del sistema.

## Qué hace

- Varias cuentas a la vez, cada una con su servidor de entrada y de salida (IMAP y SMTP, SSL o STARTTLS).
- Árbol de carpetas por cuenta, lista de mensajes y panel de lectura.
- Redactar, responder, reenviar y adjuntar archivos.
- Programar un envío para una fecha y hora.
- Aviso cuando llega correo y el programa siempre disponible en la bandeja del sistema.
- Actualización automática desde el canal dev o stable de serviciosderadio.com.

## Atajos

| Tecla | Qué hace |
| --- | --- |
| F5 | Actualizar la lista de correos del servidor |
| Ctrl+N | Mensaje nuevo |
| Ctrl+Mayús+N | Programar un envío |
| Ctrl+R | Responder |
| Ctrl+Mayús+R | Reenviar |
| Supr | Eliminar el mensaje seleccionado |
| F6 | Cambiar entre carpetas, mensajes y lectura |
| Ctrl+A | Añadir una cuenta |
| Ctrl+U | Buscar actualizaciones |

## Cómo está hecho

- `core/`: motor independiente de Windows, sin librerías externas. IMAP, SMTP y MIME (cabeceras,
  acentos y codificaciones, multipart, adjuntos, HTML a texto). Se prueba en Linux y Windows con
  `ctest`.
- `win/`: la aplicación. Transporte TLS con SChannel (el cifrado propio de Windows, sin OpenSSL),
  cuentas cifradas con DPAPI, ventana, bandeja del sistema y actualizador.
- Instalador con Inno Setup y compilación en GitHub Actions (Windows, pruebas, instalador).

## Pruebas

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Licencia: todos los derechos reservados, ver `LICENSE`. El código es visible solo para lectura.
