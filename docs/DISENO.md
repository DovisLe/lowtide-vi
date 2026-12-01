# Diseño de Lowtide VI

Estado: **fases 1, 2 y 4 terminadas** (sección 12). Las cifras son órdenes de magnitud; las medidas
exactas dependen de la versión del juego y viven en la carpeta local, no aquí.

En este documento, "la capa de referencia" es una capa de compatibilidad ya existente
que arranca el mismo juego. Lowtide VI no comparte código con ella; se cita solo para
explicar en qué se diferencia el diseño.

## 1. Objetivo

Ejecutar en Windows x64 un juego de consola x64 con un control lo más parecido posible
a tener su código fuente:

- observar cualquier función del juego;
- sustituir cualquier función, o un subsistema entero, por código propio;
- optimizar para una tarjeta gráfica de 8 GB.

El código del juego es x64 nativo: no se emula el procesador.

## 2. Idea central

Tratar el ejecutable como una biblioteca de funciones sin cabeceras. El centro del
proyecto no es la traducción de la interfaz de consola, sino dos piezas:

1. una **base de funciones** local, con una fila por función del ejecutable;
2. un **gestor de ganchos** que permite observar o sustituir cualquiera de ellas desde
   C++ normal.

Las funciones importadas del sistema de la consola y los métodos de sus objetos son
filas de la misma base. Todo lo demás (cargador, memoria, gráficos) se construye
alrededor de eso.

Una capa que solo responde a las importaciones controla unos cientos de funciones. El
ejecutable contiene del orden de 300.000 propias.

## 3. Piezas

| N.º | Pieza | Responsabilidad |
|---|---|---|
| 0 | Frontera del repositorio | El repositorio solo contiene mecanismo. Todo lo que dependa de una versión del juego (direcciones, firmas, cabeceras generadas, cachés) vive en una carpeta local por huella del ejecutable. Una comprobación previa al commit rechaza direcciones, binarios y rutas locales. Un "juego" de prueba propio permite probar todo sin el juego real. |
| 1 | Telemetría y configuración | Contadores y eventos por hilo, siempre compilados. Un único registro de variables con tipo, valor por defecto y si se puede cambiar en marcha. Comparación A/B en la misma escena. |
| 2 | Base de funciones y herramientas | Por función: dirección relativa, tamaño, huella de sus bytes, llamadores. Encima, ficheros mantenidos a mano con nombre, firma, subsistema y grado de evidencia (leído, medido o deducido). Un analizador valida que cada función se decodifica entera. Un generador emite cabeceras C++ locales. |
| 3 | Zona de código propia | Memoria ejecutable reservada cerca de la imagen del juego, con información de desenrollado de pila registrada. Aloja trampolines, relés y sondas. |
| 4 | Gestor de ganchos | Verifica la huella antes de tocar nada. Modos: envoltorio tipado, sustitución, sonda sin firma, parche de sitio de llamada e intercambio de puntero en tablas. Cada gancho salta por un interruptor de 8 bytes. |
| 5 | Banco de pruebas (opcional) | El conjunto de las piezas 1 a 4, cargado dentro de una capa existente que ya dibuja, para validar el control antes de tener cargador y dibujado propios. No es parte del producto. |
| 6 | Anfitrión y carga | Ejecutable anfitrión mínimo y el resto en una biblioteca. Carga una copia preparada del ejecutable del juego mediante el cargador de Windows, en una dirección elegida por el anfitrión. Permite parar antes de ejecutar. |
| 7 | Plan del espacio de direcciones | El anfitrión reserva al arrancar todas las zonas que el juego va a necesitar. Una tabla de rangos guarda dueño, clase y respaldo de cada una. |
| 8 | Superficie de consola | Tabla declarativa de importaciones: propia, de Windows, del juego o sin implementar. Cada importación pasa por una pasarela permanente, también las que van a Windows. Denegar por defecto. |
| 9 | Hilos, fases y trabajos | Los hilos del juego nacen por un trampolín que les da contexto y nombre. Fases de arranque a las que se puede enganchar código. Un único sistema de trabajos de la capa. |
| 10 | Pase estático de instrucciones | Antes de ejecutar, reescribe las instrucciones propias del procesador de la consola que el del PC no tenga. |
| 11 | Módulos de subsistema | Bibliotecas que declaran qué funciones del motor toman. Si alguna no cuadra con la versión del juego, el módulo no se activa y rige el camino normal. |
| 12 | Sistema de consola mínimo | Memoria, tareas asíncronas, ficheros y carga rápida de disco. Audio, partidas guardadas y vídeo no bloquean el primer fotograma. |
| 13 | Frente gráfico | Las órdenes gráficas del juego se graban en un formato intermedio propio. Detrás, dos implementaciones: una nula (no dibuja, sirve para desarrollar el lado del procesador) y una sobre Direct3D 12. |
| 14 | Memoria gráfica por clases | Para cada zona se registra quién la escribe y quién la lee. Cada atajo lleva un verificador por huella que demuestra que cubre lo que dice cubrir. |
| 15 | Sombreadores, texturas y pasadas | Caché local de sombreadores por huella. Texturas subidas al llegar del disco, con los niveles de detalle que el juego realmente mapea. Un único asignador de memoria de vídeo con presupuesto y desalojo. Tabla de pasadas: ejecutar, saltar, sustituir o medir. |

## 4. Mecanismos de control

- Llamar a una función del motor por su nombre desde C++ y leer o escribir sus
  estructuras por campo.
- Envoltorio tipado sobre cualquier función con nombre: ver y cambiar argumentos y
  resultado, o no llamar a la original.
- Sonda sin firma sobre cualquier dirección: número de llamadas, llamadores, tiempo.
- Interruptor por gancho: activar, desactivar o cambiar una sustitución en marcha.
- Pasarela en cada importación: contar, trazar, sustituir o denegar.
- Módulos que toman un conjunto de funciones o un rango de memoria, y lo devuelven al
  apagarse.
- Fases de arranque para inyectar código en momentos concretos, y parada antes de
  ejecutar.
- Formato gráfico intermedio inspeccionable: medir, saltar o sustituir una pasada
  entera sin tocar el motor.
- Cerrojo de versión: nada se instala si la huella en memoria no coincide con la base.
- Nombres en todas partes: fallos, perfiles y registros muestran el nombre de la
  función.

## 5. Decisiones cerradas

1. **Proceso.** Anfitrión mínimo, resto en biblioteca, y copia preparada del ejecutable
   cargada por Windows dentro del proceso del anfitrión, como biblioteca. El
   almacenamiento por hilo del juego va en una reserva al principio del del anfitrión
   (sección 12, "Almacenamiento por hilo"). Arrancar la copia como proceso propio
   también funciona, pero queda como alternativa.
2. **Sombreadores.** El recompilador no entra en el repositorio. Lowtide VI solo lee
   una caché local. De dónde sale esa caché es una decisión pendiente (sección 10).
3. **Dependencias de terceros.** Se descargan al compilar; no se copian al repositorio.
4. **Atajos de memoria.** Ninguno se da por bueno sin su verificador y sin el camino
   genérico como reserva.
5. **Nada de descargar código en marcha.** Los ganchos se instalan antes de ejecutar el
   juego y después solo se conmutan por su interruptor.
6. **Desensamblador.** Zydis, descargado al compilar con una versión fijada. Lo usan el
   gestor de ganchos y, más adelante, la delimitación de funciones hoja.
7. **Una sola versión del juego.** Lowtide VI se construye para la versión del
   ejecutable que hay hoy. No se busca que los nombres ni los ganchos sobrevivan a una
   actualización.

## 6. Fases

| Fase | Contenido | Duración estimada | Hecho cuando |
|---|---|---|---|
| 1 | Repositorio, comprobación previa al commit, juego de prueba, telemetría mínima, base de funciones y sus herramientas | 2–3 semanas | La herramienta nombra una dirección del ejecutable real y la comprobación rechaza un commit de prueba con direcciones |
| 2 | Zona de código y gestor de ganchos, sobre el juego de prueba | 2–4 semanas | Pasan las pruebas de la lista de abajo |
| 3 | Banco de pruebas dentro de una capa existente (opcional) | 2–4 semanas | Hay un primer módulo que cambia el comportamiento del juego sin direcciones en el repositorio |
| 4 | Cargador propio, sin ejecutar el juego | 2–3 semanas | Se llega a "importaciones enlazadas" con el ejecutable real y el modelo de proceso está decidido con datos |
| 5 | Primer fotograma presentado, sin dibujar | 2–3 meses | Se presenta el primer fotograma y cada función no implementada que se invoque queda listada con su llamador |
| 6 | Dibujado nulo y recuento de sombreadores | 3–5 semanas | Se sabe hasta dónde llega el juego sin dibujar y existe el recuento |
| 7 | Primeros fotogramas dibujados y correctos | Varios meses | El primer menú se ve bien, sin dibujados descartados |

Pruebas de la fase 2:

- sustitución de una función cuyo inicio usa direcciones relativas;
- envoltorio que cambia un argumento y el resultado;
- sonda que registra llamadores;
- excepción de C++ que cruza una sustitución y la captura su llamador;
- recorrido de pila a través de un trampolín;
- rechazo de un inicio de función con un salto entrante;
- conmutación del interruptor con hilos en marcha.

El modelo de memoria gráfica, las texturas con niveles parciales y el ajuste a 8 GB
vienen después de la fase 7 y no se estiman todavía.

Si se omite la fase 3, el gestor de ganchos no se prueba contra el juego real hasta
después de la fase 5.

## 7. Diferencias respecto a la capa de referencia

- El punto de control es la función del motor, no la frontera de importaciones.
- Base de funciones generada por análisis, con cabeceras C++ generadas.
- Ganchos con desensamblador, reubicación verificada y desenrollado de pila registrado.
- Todas las importaciones pasan por una pasarela propia.
- Espacio de direcciones reservado al arrancar, con tabla de rangos.
- Instrucciones de consola reescritas antes de ejecutar, no descubiertas por excepción.
- La capa es dueña de los hilos del juego.
- Memoria gráfica guiada por lo que el motor avisa, con la vigilancia como reserva.
- Texturas subidas al llegar del disco, con niveles tomados de lo que el juego mapea.
- Grabación a un formato intermedio desde el primer día, con dibujado nulo.
- Subsistemas como módulos que se apagan solos si la versión no coincide.
- Configuración tipada única y diagnóstico en el mismo binario.
- Ningún dibujado se descarta en silencio.

Se conserva: sin emulación de procesador, Direct3D 12 como destino, identidad del juego
por huella del ejecutable y verificación de bytes antes de parchear.

## 8. Advertencias de la revisión

- **Calendario.** Para una persona, llegar a fotogramas dibujados es cerca de un año.
- **No hay nombres gratis.** El ejecutable no conserva información de tipos del motor.
- **Las firmas no son fiables.** El compilador del juego pudo eliminar o cambiar
  argumentos. Cada firma se confirma en el desensamblado y con una sonda antes de
  sustituir. Una fila "deducida" solo admite sonda.
- **El salto a código propio necesita un relé.** Una biblioteca rara vez queda a
  distancia de salto corto de la imagen.
- **Instalar ganchos en marcha no es seguro.** No se conocen todos los hilos que
  ejecutan código del juego.
- **El dibujado nulo no es trabajo de días.** Necesita todo el frente gráfico con
  respuestas correctas.
- **Reiniciar no es barato.** Llegar a una escena útil lleva bastante más que al primer
  fotograma.
- **Los objetivos numéricos son metas, no datos**, hasta compararlos con una medición
  en la misma escena y máquina.

## 9. Preguntas abiertas

- ¿Pide el juego direcciones fijas para sus reservas grandes, o solo un rango?
- ~~¿Funciona reservar el almacenamiento por hilo en el anfitrión con este
  ejecutable?~~ Sí, y hace falta: el juego lee el primer puesto de la tabla sin mirar
  su número.
- ~~¿Acepta Windows la copia preparada como ejecutable real?~~ Sí, de las dos formas:
  como biblioteca dentro del anfitrión y como proceso propio.
- ¿Avisa el motor de todas las escrituras destinadas a la tarjeta?
- ¿Pasan todas las constantes gráficas por un único repartidor?
- ¿Qué escribe la tarjeta y lee después el procesador? Es el mayor desconocido.
- ¿Cuántos sombreadores traen una forma utilizable directamente en PC?
- ¿Comprueba el juego la integridad de su propio código?
- ¿Usa fibras, cuántos hilos crea, y dimensiona su carga según la memoria que se le
  informa?
- ¿Acepta el controlador de la tarjeta abrir memoria del juego como memoria gráfica?

## 10. Decisiones pendientes del autor

- **Origen de los sombreadores traducidos:** herramienta externa provisional o
  recompilador propio.
- ~~**Licencia del proyecto.**~~ GPL-3.0-or-later, la misma que la capa de referencia:
  permite tomar de ella lo que convenga. El autor delegó la elección.
- **Formatos de textura y audio de consola:** reimplementar o tomar de terceros.
- **Carpeta local:** dentro del árbol e ignorada por git, o fuera del árbol.

## 11. Supuestos sin medir

No se ha hecho una medición de partida con la capa de referencia. Quedan como
supuestos, a confirmar cuando Lowtide VI pueda medir por sí mismo:

- cuánto del fotograma se lleva el reescalador del juego en una tarjeta de 8 GB;
- si el fotograma queda limitado por la tarjeta o por el procesador al quitarlo;
- cuánto tarda en alcanzarse una escena de referencia desde el arranque.

Afectan al orden del trabajo de optimización posterior a la fase 7, no a las fases 1
a 4.

## 12. Estado

### Fase 1: terminada

| Pieza | Dónde | Qué hace |
|---|---|---|
| Telemetría y configuración | `src/core` | Contadores con nombre, anillo de eventos por hilo, volcado por fotograma en JSON Lines y registro de variables de configuración con tipo. |
| Base de funciones | `src/titledb` | Lee el ejecutable, lista sus funciones con padre de cada fragmento, calcula una huella por función, guarda la base en un fichero local y gestiona el fichero de nombres. |
| Herramienta `lt` | `tools/lt` | `scan`, `info`, `sym`, `names import`, `names check` y `names list`. |
| Título de prueba | `tests/fixture` | Ejecutable propio con los rasgos de uno grande: excepciones, variables por hilo, tablas de saltos, ensamblador. |
| Guardián | `tools/guard` | Comprobación previa al commit que hace cumplir `NOTICE.md`. |

Criterio de la fase, comprobado: la herramienta nombra direcciones del ejecutable real
y el guardián rechaza un fichero preparado para commit que contiene una dirección.

### Fase 2: terminada

| Pieza | Dónde | Qué hace |
|---|---|---|
| Zona de código | `src/hook` | Memoria propia a menos de 2 GiB del módulo, con una parte de código que se sella y otra de datos que sigue escribible. |
| Lectura de instrucciones | `src/hook` | Sobre Zydis: longitud de cada instrucción, si desvía el flujo y qué bytes suyos dependen de dónde esté. |
| Plan de parche y trampolín | `src/hook` | Qué instrucciones del inicio hay que mover, cómo se corrigen al moverlas y cuándo no se puede. |
| Gestor de ganchos | `src/hook` | Sustitución, sonda, interruptor por gancho, cerrojo de huella y descripción de pila del código puente. |
| `lt_hookscan` | `src/hook/tools` | Cuenta, sin cargar nada, cuántas funciones de un ejecutable admiten gancho. |

Criterio de la fase, comprobado sobre el título de prueba, en Debug y en Release:

- sustituir una función cuyo inicio usa direcciones relativas;
- envoltorio que cambia un argumento y el resultado;
- sonda que registra llamadores;
- excepción de C++ (y estructurada) que cruza una sustitución y la captura su llamador;
- recorrido de pila con ganchos puestos, y deshacer un marco detenido en cada
  instrucción del trampolín;
- rechazo de un inicio de función con un salto entrante;
- conmutación del interruptor con hilos en marcha.

Además: una sonda en cada función exportada del título a la vez, con el título
comportándose igual que sin ellas, y retirada de todos los ganchos dejando cada función
con su huella original.

Sobre el ejecutable real solo hay análisis estático, con `lt_hookscan`: de las
funciones de la tabla que no son fragmentos, admiten gancho todas salvo unas pocas
decenas. Eso dice que el inicio de cada función se puede mover; no dice que el gancho
funcione en marcha, que no se puede probar hasta que exista el cargador (fase 4).

### Fase 4: terminada

| Pieza | Dónde | Qué hace |
|---|---|---|
| Copia preparada | `src/loader` | Copia del ejecutable con los cambios justos para que Windows la cargue sin ejecutar nada suyo ni buscar sus bibliotecas: sin punto de entrada, sin lista de avisos TLS, sin tabla de importaciones y con base fija. El código y los datos no se tocan. Vive en la carpeta local. |
| Plan de direcciones | `src/loader` | Aparta la dirección preferida del juego en cuanto se conoce y lleva la tabla de zonas: de quién es cada una y qué hay detrás. |
| Búsqueda de instrucciones | `src/loader` | Recorre todo el código, también el que queda entre las funciones de la tabla, y localiza las instrucciones que el procesador de la consola tiene y el del PC puede no tener. |
| Pase de instrucciones | `src/loader` | Antes de ejecutar nada, sustituye las que este PC no tiene: las que son avisos al procesador se anulan en el sitio; las que hacen algo se desvían a un trozo de código propio que hace lo mismo. |
| Reglas de importación | `src/loader` | Tabla declarativa: cada importación es propia, de Windows, del juego o denegada. Se deniega por defecto. Las reglas del repositorio hablan de familias de bibliotecas de Windows; las de un juego concreto van en `imports.tsv`, en su carpeta local. |
| Pasarelas | `src/loader` | Una por importación, con dirección permanente. Tres modos que se cambian en marcha: directa, contando llamadas, o denegando y apuntando quién llamó. |
| Cargador | `src/loader` | Une lo anterior: prepara la copia, deja que Windows la mapee, pasa el pase de instrucciones, enlaza las importaciones y hace lo mismo con cada biblioteca del juego de la que se importa. Deja un gestor de ganchos listo sobre el juego. No llama al punto de entrada. |
| `lowtide load` | `src/main.cpp` | El anfitrión: carga, enlaza, informa y se para. |
| `lt_instrscan`, `lt_procmodel` | `src/loader/tools` | Recuento de instrucciones de consola sin cargar nada, y los dos experimentos del modelo de proceso. |

Criterio de la fase, comprobado con el ejecutable real:

- se llega a "importaciones enlazadas": todas las casillas del juego y de las
  bibliotecas que trae quedan apuntando a una pasarela (o al dato, si lo importado es
  un dato), y las que no tienen a nadie detrás quedan listadas por biblioteca;
- todas las funciones de la tabla, ya cargadas, tienen la huella que dice la base, y
  admiten gancho las mismas que decía el análisis sin cargar;
- una sonda se instala y se retira en el punto de entrada;
- no se ejecuta nada del juego.

#### El modelo de proceso, decidido con datos

Los dos experimentos están en `lt_procmodel` y se pasaron sobre el ejecutable real.

| Pregunta | Como biblioteca en el anfitrión | Como proceso propio |
|---|---|---|
| ¿Windows acepta la copia? | Sí | Sí |
| ¿Cae en su dirección preferida? | Sí, sin reubicar nada | Sí |
| ¿Tiene almacenamiento por hilo? | Sí: en el hilo que carga, en los que ya existían y en los nuevos | Sí |
| ¿Windows registra su tabla de funciones? | Sí | Sí |
| ¿Se puede parar antes de ejecutar? | Sí, sin hacer nada: no tiene punto de entrada | Sí, con una biblioteca ancla que toma el control antes |

Las dos formas sirven. Se queda la primera, que es la que ya decía el diseño: el
anfitrión arranca antes que nada del juego, reparte el espacio de direcciones, crea él
los hilos del juego y puede parar sin ayuda. La segunda se guarda como alternativa por
si algo del juego exige ser el ejecutable del proceso; lo que se pierde con la primera
(que Windows diga que el ejecutable del proceso es el juego) se resuelve en la pasarela
de las pocas funciones que lo preguntan.

El experimento de reservar el almacenamiento por hilo en el anfitrión se dio primero
por innecesario, porque Windows se lo da a la copia preparada como a cualquier
biblioteca. Era un error, que salió al ejecutar el juego: ver "Almacenamiento por
hilo", más abajo.

#### Lo que enseñó el pase de instrucciones

El ejecutable real tiene unas cuarenta instrucciones de consola, de cuatro clases. Una
capa que las descubre por excepción solo conoce las que el juego llega a ejecutar, que
en el arranque son la décima parte. Más de la mitad son operaciones de verdad (borrar
una línea de caché, copiar un campo de bits) y no avisos que se puedan anular; y un
tercio está en funciones hoja, fuera de la tabla de funciones. Todas quedan reescritas
antes de ejecutar.

### Primer arranque (inicio de la fase 5)

`lowtide run` carga el juego y le da el control en un hilo creado por el anfitrión.
Antes llama a los avisos TLS de alta de proceso; los de alta y baja de hilo los reenvía
el aviso TLS del propio anfitrión. El juego recibe su propia línea de órdenes, y las
funciones que preguntan cuál es el ejecutable del proceso le responden con él. El
anfitrión usa la biblioteca de C estática, para que la de Windows sea solo del juego.

Cuando el juego se para, el anfitrión dice por qué (función sin nadie detrás, fallo,
salida o tiempo agotado), dónde, con qué pila y qué importaciones había llamado.

- **Título de prueba:** se ejecuta entero dentro del anfitrión y pasa su
  autocomprobación (excepciones, hilos, almacenamiento por hilo, avisos TLS), salvo las
  dos comprobaciones que miran lo que el cargador cambia a propósito.
- **Ejecutable real:** arranca la biblioteca de C, entra en los constructores globales
  y se para en la primera función de consola, que es de memoria. Es la misma primera
  parada que tuvo la capa de referencia. Con `--keep-going` (devolver cero y seguir) la
  siguiente es la reserva de memoria de consola, y sin memoria el juego se detiene él
  solo. El trabajo de la fase 5 empieza por ahí.

### Almacenamiento por hilo

Un ejecutable recibe siempre el primer puesto de la tabla de almacenamiento por hilo de
su proceso, y el compilador del juego lo aprovecha: en parte de su código lee ese
puesto directamente, sin mirar su número. Cargado como biblioteca, Windows le daba otro
puesto, y esas lecturas caían en el almacenamiento del anfitrión.

Ahora el primer puesto, que es el del anfitrión, empieza con una reserva vacía. El
cargador copia ahí la plantilla del juego en cada hilo (en los que ya existen al
cargar, y en cada hilo nuevo antes de que ejecute nada del juego) y le escribe al juego
que su puesto es ese. La copia preparada ya no anuncia su directorio TLS, para que
Windows no lo gestione; una vez cargada se le devuelve la entrada, porque el juego
puede leer sus propias cabeceras.

Que la reserva queda al principio del bloque depende del orden en que el enlazador
coloca las variables por hilo del anfitrión. No se da por hecho: se comprueba al
arrancar, y si no se cumple el juego no se carga.

### Fase 5, paso 1: memoria de consola

| Pieza | Dónde | Qué hace |
|---|---|---|
| Memoria de consola | `src/console` | Las funciones de `xmem` y la configuración de memoria gráfica: reservas con los límites de dirección de la consola, reparto general, páginas físicas de 64 KiB que se muestran en una o varias direcciones a la vez, y lo que se le dice al juego sobre cuánta memoria tiene y usa. |

Qué espera el juego de cada función sale de leer la capa de referencia. Lo que cambia:

- la memoria del juego no se vigila ni se copia: eso era para la parte gráfica de la
  capa de referencia, y aquí la parte gráfica se enterará por las funciones del motor;
- cada reserva queda en un registro con quién la pidió;
- al juego se le dice cuánta memoria usa él, no cuánta usa el proceso entero.

Con esto el juego real pasa su arranque de memoria (dos ventanas grandes para páginas
físicas y varias reservas con contenido), termina todos sus constructores globales,
entra en su función principal y en la inicialización del juego, y se para al iniciar
la red, que está denegada por regla.

### Fase 5, paso 2: red y mando

| Pieza | Dónde | Qué hace |
|---|---|---|
| Red | `src/console` | Una consola sin cable. La red de Windows se usa tal cual y se vigilan las salidas: conectar o enviar fuera de este equipo falla como sin red, los nombres ajenos no se resuelven, escuchar en todas las interfaces se queda en este equipo y HTTP va sin intermediarios. La lista de funciones de red permitidas es cerrada: lo que no está en ella sigue denegado. Queda apuntado adónde quiso ir el juego. |
| Mando | `src/console` | El objeto de entrada de la consola, sin ningún dispositivo: no hay lecturas, los avisos se aceptan y nunca se llaman. |

El criterio de la red es el de la capa de referencia; la lista cerrada es añadida. El
mando sin dispositivos es provisional: sirve para que el arranque siga, no para jugar.

El sonido no está escrito todavía. El juego no lo ha pedido aún, y se escribirá cuando
lo pida, para poder comprobarlo con el propio juego.

Con esto el juego real pasa el inicio de la red y la creación del objeto de entrada, y
se para al pedir la lectura rápida de disco, que es el paso siguiente.

### Fase 5, paso 3: ficheros y lectura de disco

| Pieza | Dónde | Qué hace |
|---|---|---|
| Ficheros | `src/console` | Toda función del juego que recibe una ruta pasa por aquí. La unidad con la que el juego nombra su carpeta es su carpeta real. Esa carpeta es de solo lectura: lo que el juego escribe, crea, borra o renombra dentro de ella va a una carpeta aparte de la carpeta local, y al leer se mira primero ahí. |
| Lectura rápida de disco | `src/console` | La fábrica que abre ficheros y crea colas de peticiones y tablas de estado. Cada petición lee de un fichero o de memoria, descomprime si hace falta y escribe en una dirección o en páginas físicas dadas por su número. Las peticiones corren en paralelo; se dan por terminadas en el orden en que se encolaron. |
| Descompresión | `src/console` | zlib, escrita aquí para no depender de una biblioteca externa. |

Qué espera el juego de la lectura de disco sale de leer la capa de referencia. El
reparto del trabajo entre hilos es más simple que el suyo, y la carpeta de solo lectura
con escritura aparte es propia.

Con esto el juego real abre sus doce paquetes de datos, pide sus primeras páginas
físicas, crea su ventana y llega a pedir el dispositivo gráfico, que es el paso
siguiente y el mayor de la fase.

Pendiente dentro de este paso, porque el juego no lo ha pedido todavía:

- el formato de textura empaquetada de la consola (las peticiones que lo piden fallan
  y quedan apuntadas);
- los listados de carpeta no incluyen lo que solo existe en la carpeta de escritura;
- la descompresión propia es correcta pero no rápida: si la carga se alarga, se cambia
  por una biblioteca hecha para eso, con permiso del autor;
- las funciones de fichero de la biblioteca de C (`fopen` y familia) no pasan por la
  pieza de ficheros;
- los servicios de consola: el juego buscó su biblioteca, no la encontró y siguió sin
  ella.

### Fase 5: qué consola cree ser el juego

El juego decide su perfil leyendo del registro del sistema qué modelo de consola es. En
un PC esa clave no dice nada, y el juego se toma por el modelo grande: más presupuesto
de memoria, más reserva para datos y ventanas de direcciones mayores. Lo decía ya un
informe anterior del ejecutable; al arrancarlo con el cargador propio se vio que estaba
pasando.

Ahora el registro que ve el juego es de la capa (`src/console`, `system.cpp`): responde
a esa pregunta con el modelo elegido, el pequeño por defecto, y a ninguna otra, de modo
que el juego tampoco lee nada del registro del equipo. `lowtide run --console x` elige
el grande.

Medido con el juego real, en el mismo punto del arranque: con el modelo pequeño reserva
con contenido algo menos de dos tercios de lo que reserva con el grande, y pide menos
páginas físicas. Es la primera decisión de memoria que se toma desde la capa y no desde
el juego.

### Fase 5, paso 4: el dispositivo gráfico que escucha

`src/graphics` (`lt_graphics`) son los objetos que el juego recibe cuando pide el
dispositivo de la consola: dispositivo, colas, señales, listas de órdenes y sus reservas,
montones de descriptores, recursos, firmas raíz, operaciones de dibujo y los objetos de
pantalla. Qué espera el juego de cada método se ha leído en la capa de referencia.

Por ahora el dispositivo solo escucha. Contesta lo que el juego necesita para seguir,
cuenta lo que se le pide y no dibuja nada:

- Cada objeto tiene su tabla de métodos completa. Un método que todavía no está escrito
  para la ejecución y dice qué objeto y qué posición se pidió, y desde dónde, igual que
  una función importada sin nadie detrás. Así cada arranque dice qué falta.
- Las listas tienen la forma que lee el código del juego, con el cursor de escritura y sus
  límites a cero: al juego nunca le cabe una orden escrita por su cuenta y todas llegan
  por la tabla.
- Una lista enviada se da por ejecutada al momento, y una señal pedida a la cola queda
  puesta en cuanto se pide. Lo que la tarjeta escribiría en memoria (valores al final de
  una lista, copias) se escribe al momento si esa memoria existe.
- Los recursos que piden memoria al dispositivo la reciben del reparto general de la
  consola, como en la consola: el juego lo desvía a un bloque suyo y comprueba que sus
  texturas de pantalla lo llenan. Por eso el tamaño de un destino de dibujo se calcula
  con los bloques de 64 KiB de la consola.
- El rango de direcciones de la tarjeta no tiene memoria detrás: las peticiones de poner
  páginas en él se cuentan y nada más.

Con esto el juego termina su arranque gráfico entero y pasa a crear sus texturas.

### Fase 5, paso 5: el orden de memoria de las texturas de la consola

La consola no guarda una textura fila a fila: la trocea en bloques y ordena los
elementos dentro de cada bloque, con los niveles pequeños juntos al principio. El juego
cuenta con ese orden: pide a una biblioteca de la consola (`xg_xs`) cuánto ocupa cada
textura y dónde cae cada nivel, guarda esos números en sus tablas y carga los datos del
disco ya ordenados así.

`src/graphics/src/texture_layout.cpp` calcula ese orden (tamaño, alineación, sitio de
cada nivel y cada capa, dirección de cada elemento) y copia entre memoria ordenada y
filas normales, en los dos sentidos. El algoritmo es el de la biblioteca de direcciones
de AMD, a través de la capa de referencia; su aviso de licencia va en la cabecera.
`xg.cpp` son las dos funciones que importa el juego y el objeto calculador que devuelven.
Los tamaños de recurso que da el dispositivo salen del mismo cálculo.

La prueba compara 21 texturas (2D, 3D, lineales, con y sin cola de niveles) con los
valores de la biblioteca original: tamaño, primer nivel de la cola y la dirección de
todos y cada uno de sus elementos.

Límite: los modos que usan destinos de dibujo y profundidades dependen de la
configuración interna de la tarjeta de la consola. Para ellos se calcula el tamaño pero
no la dirección de cada elemento, así que no se pueden copiar; esas texturas las escribe
la tarjeta, no el disco.

Con esto el juego crea sus texturas, pide sus más de cincuenta mil operaciones de
dibujo, lee del disco, presenta sus primeros fotogramas y se para al arrancar el sonido
(`AcpHal`). Sin hacer: el sonido, y todo lo que dibuja.

### Fase 5, paso 6: el sonido, en silencio, y las bibliotecas del juego iniciadas

`src/console/src/audio.cpp` contesta al hardware de audio de la consola sin sacar sonido,
pero como lo haría el hardware: la memoria de audio (`AcpHal`: bloques con dirección de
32 bits, en páginas propias del sistema y no en el montón del anfitrión), las tablas de
contextos, el coprocesador que acusa cada orden, las voces XMA (las tramas se recorren
de verdad por su cabecera, así que las entradas se gastan, las vueltas se dan y el
anillo de salida avanza; cada trama son 512 muestras a cero), el descodificador Opus
(`xapu`: un resultado por orden, con las muestras que dice el byte de cabecera del
paquete, a cero) y el DSP (`chad`: cada bloque se completa al enviarlo, salida a cero).
XAudio2 va a la biblioteca de Windows, como en la capa de referencia. Comportamiento de
cool_fox: `victory-hle/src/modules/{audio,apu,dsp}.rs` y, para las tramas,
`victory-formats/src/xma.rs`.

Pasado el sonido, el juego fallaba dentro de su biblioteca HTTP: las copias preparadas
de las bibliotecas que trae el juego no tienen punto de entrada, así que Windows no las
inicia y su biblioteca de C quedaba sin preparar (la tabla de funciones de salida a
ceros, que luego se lee como un puntero codificado). `lowtide run` llama ahora a sus
avisos TLS y a su `DllMain` antes que a los del juego, como el cargador de la capa de
referencia. Sin hacer: los avisos de alta y baja de hilo a `DllMain`.

El dispositivo gráfico gana los montones de memoria, los recursos colocados en ellos y
las huellas de copia por subrecurso (las tres posiciones de la tabla del dispositivo que
la capa de referencia atiende y faltaban); el juego aún no las ha pedido.

Con esto el juego corre sin pararse los 300 s que se le dan: crea unos 4.600 recursos
(1.200 texturas), lee 346 MiB del disco, envía decenas de miles de listas y presenta
unos 30 fotogramas por segundo; a los dos minutos deja de leer y de crear, y sigue
presentando. El sonido apenas se usa: ninguna voz XMA se enciende.

### Fase 5, paso 7: un mando, llevado con el teclado

La entrada ya no es «una consola sin dispositivos». `src/console/src/input.cpp` ve un
mando que siempre está conectado, alimentado a la vez por el teclado y por todos los
mandos XInput de este equipo, y el teclado como dispositivo propio; un hilo lee el
estado cada 8 ms y hace una lectura nueva por cada cambio, con su historia para buscar
la siguiente y la anterior, y los avisos de dispositivo con su enumeración. Es la capa
de referencia (`victory-hle/src/modules/gameinput.rs`) con su opción por defecto de un
solo mando. El teclado cuenta mientras la ventana de delante es del proceso.

Teclas: Intro = A, Retroceso = B, X = X, Y = Y, Esc = Menú, Tab = Vista, flechas =
cruceta, Q/E = botones superiores, F/H = pulsar los sticks, W/A/S/D = stick izquierdo,
I/J/K/L = stick derecho, Z/C = gatillos.

`lowtide run --keys 150:Enter,190-191:W` pulsa teclas a su hora (contada desde el
arranque) sin nadie delante ni ventana al frente; las pruebas cambian el origen de la
entrada por uno de mentira.

Con el mando el juego pregunta por el mando y el teclado en cada fotograma y recorre las
lecturas nuevas del teclado, pero pulsar Intro (guionizado o con el teclado de verdad)
no le hace salir de la pantalla en que está: no lee más del disco ni crea nada. La
candidata es la falta del motor de juego de la consola (`xgameruntime`, usuarios y
colas de tareas), que el juego busca al arrancar y no encuentra; no está comprobado.

### Fase 5, paso 8: el motor de juego de la consola

Comprobado antes de escribirlo: `src/console/src/libraries.cpp` deja ver lo que el juego
carga por su cuenta (LoadLibrary*, GetModuleHandle* que fallan, GetProcAddress), una vez
cada nombre, con quién lo pidió. El juego pedía `xgameruntime.dll` y sus funciones
`*ApiImpl`, y Windows le daba **el motor de juegos de PC de este equipo** (el de
System32): el juego hablaba con él, fuera de la capa. Ahora la capa contesta esa
biblioteca con un manejador propio (`runtime.cpp`), y una búsqueda por nombre en una
biblioteca de Windows da la función propia de la capa si la hay, como al enlazar.

Cada llamada del juego al motor pide un objeto de su área a `QueryApiImpl`; el informe
de `lowtide run` dice qué parejas (proveedor, interfaz) pidió, cuándo, desde dónde y si
tienen objeto. Escritas, de la capa de referencia (`victory-hle/src/modules`):
colas de tareas y llamadas asíncronas (`runtime_async.cpp`, de `xasync.rs`), el usuario
(`runtime_user.cpp`: uno local, con la sesión iniciada, sin conexión), juego, áreas
disponibles, invitaciones, sucesos, paquete y almacenamiento local (`runtime_title.cpp`;
el identificador y la cuota salen del manifiesto del juego; el almacenamiento es la
unidad T, una carpeta dentro de lo que escribe el juego), sistema, red sin conexión,
HDR, ventanas, captura y voz muda (`runtime_system.cpp`), guardados con versiones todo o
nada (`runtime_saves.cpp`, en `escrito/guardados`) y tienda sin conexión con la licencia
del juego activa (`runtime_store.cpp`). Nada sale de la máquina: lo que pediría el
servicio contesta «sin red».

Con el motor el juego lee más (563 MiB, 68 ficheros) y, tras pulsar Intro, pregunta por
su licencia y pasa a dibujar el doble por fotograma, pero no carga el mundo. Sus 126
peticiones de lectura fallidas son todas texturas empaquetadas en BCPack, que no está
escrito.

### Fase 5, paso 9: texturas empaquetadas (BCPack)

El hardware de lectura de la consola deshace, además de zlib, BCPack: un empaquetado sin
pérdida de bloques BC1 y BC3 a BC7 (rANS en 12 o 16 carriles entrelazados, con
referencias a bloques anteriores y a un diccionario por formato). `src/console/src/bcpack.cpp`
lo descomprime, traducido de la capa de referencia (`victory-formats/src/bcpack.rs`), y
`storage.cpp` lo usa como ella: los bits 1 a 4 de las opciones de la petición dan el
formato BC; con zlib a la vez, primero se infla (al tamaño intermedio de la petición) y
luego se desempaqueta; el destino puede ser una dirección o una lista de páginas.

Las tablas del formato (modelos, rangos, códigos de control de BC7 y diccionarios; 77.982
bytes) **no están en el repositorio**. Se leen al arrancar de
`local/<id>/bcpack-tables.bin`, el fichero que la capa de referencia lleva junto a su
`bcpack.rs` (se copia de ahí a mano, una vez). Al leerlo se comprueba como allí: tamaño
exacto, ningún cubo vacío y cada uno de los 128 modelos cubriendo justo 65536; un fichero
que no cumple se rechaza. Sin él `lowtide run` lo avisa al arrancar y en la línea del
disco, y las peticiones empaquetadas siguen fallando con ese motivo.

La prueba `lt_bcpack_tests` usa tablas y flujos hechos por ella misma (bloques BC4 con y
sin referencias, BC7 en modo 6, trozos largos, todos los formatos de carriles, entradas
dañadas y ruido); con `-DLT_BCPACK_TABLES=<fichero>` además lee las tablas de verdad, y
sin él se las salta.

### El port: funciones del motor sustituidas por las nuestras

`src/port` (`lt_port`) es donde una función del motor del juego pasa a ser nuestra. El
juego sigue llamando a su función; el gestor de ganchos hace que esa llamada llegue a
nuestro código.

En el repositorio va solo el mecanismo. Lo que depende de la versión del juego (qué
función se engancha, dónde está cada campo de sus estructuras, qué bits lleva cada
palabra) se lee de un fichero de la carpeta local, `port.tsv`, y de la base de nombres.
Sin ese fichero no se sustituye nada.

Cada sustitución tiene dos modos, que se eligen al arrancar:

- `lowtide run --port verify`: el juego usa su función y la nuestra se ejecuta después,
  sin tocar nada del juego, sobre memoria aparte. Se compara el resultado de las dos y
  el informe dice cuántos coinciden. Es la forma de saber que lo leído en el
  desensamblado es correcto antes de fiarse de ello.
- `lowtide run --port replace`: solo se ejecuta la nuestra.

La primera función sustituida es la que compone las tablas de recursos: por cada
recurso de una tabla, copia el descriptor del objeto enlazado en su ranura del contexto
de dibujo. Es el trabajo que el motor hace en cada dibujo cuya tabla cambia.

Después vienen los volcados de estado: el motor guarda en su contexto de dibujo el
estado pendiente (operación de dibujo, firma raíz, tablas, búferes, destinos, visor...)
con una máscara de lo que ha cambiado, y justo antes de dibujar o de calcular un volcado
lo escribe en la lista de órdenes. Son cuatro: el de estado de dibujo, el de enlaces de
dibujo (tablas, búferes por raíz y constantes) y los dos de cálculo, uno por cada clase
de contexto. La lógica está en `src/port/src/flush.cpp`, separada de cómo se ejecuta:

- de verdad (sustituir): lee y escribe el contexto del juego y llama a la lista; donde el
  motor llama a otra función suya (pedir la lista, pedir sitio para una tabla, emitir
  barreras, buscar la operación de dibujo compilada) se llama a la del motor;
- en seco (comprobar): los campos que el volcado escribe se copian antes de que corra el
  motor; la nuestra lee esa copia, escribe en ella y apunta las órdenes en vez de
  mandarlas. Lo que mandó el motor lo apunta la propia lista: sus métodos de estado
  apuntan sus argumentos si el hilo lo pide (`lt/graphics/capture.h`). Se comparan las
  dos series, orden a orden y argumento a argumento, y los campos escritos; la entrada
  en otras funciones enganchadas (el relleno de tablas, la búsqueda de operación, el
  volcado de enlaces llamado desde el de estado) también entra en la serie.

Una parte del volcado de estado no es nuestra todavía: el seguimiento de estados de
recursos de los destinos de dibujo. Cuando está activo y hay destinos por volcar, en
sustituir el volcado entero lo hace el motor; en comprobar esa parte no se compara.

Estado (90 s de arranque, unos 2.600 fotogramas de la pantalla del principio): el
relleno de tablas y los tres volcados que el juego usa coinciden con el motor en todas
las llamadas (unas 25.000 de dibujo y 2.500 de cálculo), y el juego corre igual con los
nuestros. Lo que ese arranque no usa no está comprobado en el juego: búferes por raíz,
la operación dada a mano, las constantes de cálculo y el volcado del contexto estrecho;
el informe dice qué órdenes se han comparado de cada volcado. La prueba
`lt_port_tests` ejecuta cada volcado de verdad y en seco sobre memoria inventada.

### La tarjeta de verdad debajo del dispositivo (primer tramo)

`lowtide run --draw` pone un dispositivo de Direct3D 12 debajo del que recibe el juego
(`src/graphics/src/host`). Sin la opción, el dispositivo solo escucha, como hasta ahora,
y ninguna prueba necesita tarjeta.

Cómo está hecho:

- Las listas de órdenes del juego son grabaciones nuestras. Mientras el juego graba, la
  lista apunta, en un formato propio, las órdenes que la tarjeta sabe ejecutar. No hay
  una lista de la tarjeta por cada lista del juego (el juego crea más de seiscientas).
- Cuando el juego envía sus listas a una cola, las grabaciones se reproducen, en el
  orden de envío, contra la tarjeta. Todas las órdenes a la tarjeta salen de ese único
  sitio, bajo un cerrojo: es donde más adelante se podrá reordenar y agrupar.
- Una textura del juego solo tiene pareja en la tarjeta cuando la tarjeta la escribe o
  se presenta. La pareja se crea la primera vez que hace falta y se suelta cuando el
  juego suelta la suya. Nada de la memoria del juego se copia a la tarjeta por si acaso,
  ni se vigila, ni se compara.
- Al presentar, la textura presentada se copia a la ventana del juego (la que el juego
  crea con su propio código). La cadena de presentación tiene el tamaño de lo
  presentado y Windows la estira a la ventana, así que no hace falta un sombreador
  nuestro para escalar.
- Cada pocos fotogramas se leen cinco píxeles de lo presentado, para poder decir en el
  informe qué hay en pantalla sin mirarla.

Lo que sabe ejecutar: borrar un destino de color y presentar. Los dibujos, los cálculos
y las copias se cuentan pero no se ejecutan: necesitan los sombreadores traducidos y las
operaciones de dibujo de verdad, que son el tramo siguiente.

Medido con el juego en su pantalla inicial: todos los fotogramas que presenta llegan a
la ventana, con dos borrados por fotograma, y la tarjeta tiene pareja de cuatro texturas
(las de pantalla, 80 MiB). Lo que se ve es negro: el juego borra a negro y lo demás son
dibujos. Con `--port verify` a la vez, las sustituciones del port siguen coincidiendo
con el motor.

La prueba `lt_graphics_host_tests` recorre el camino entero con el adaptador por
software de Windows (crear la textura y su vista, grabar el borrado, enviar, presentar)
y lee de la tarjeta el color que quedó. Si la máquina no tiene Direct3D 12, se salta.

Sin hacer: esperar de verdad a la tarjeta donde el juego lo pide (las señales siguen
cumpliéndose al momento), los destinos de profundidad, y todo lo que dibuja.

### Cómo es un gancho

La función enganchada empieza con un salto de 5 bytes a un relevo de la zona. El relevo
salta por una casilla de 8 bytes, y lo que haya en la casilla decide adónde va la
función: a la sustitución, a la sonda o al trampolín, que es la función original. El
interruptor es escribir esa casilla, y por eso se puede usar con hilos dentro.

El trampolín contiene las instrucciones que ocupaban los bytes del salto y acaba
volviendo a la primera instrucción que no se movió. Al moverlas se corrigen los
operandos relativos, se ensanchan los saltos cortos y las llamadas se convierten en
"apilar la dirección de retorno original y saltar", de modo que quien es llamado vuelve
al cuerpo de la función y no al trampolín. Sin eso, una excepción lanzada desde esa
llamada no encontraría el `try` de la función.

Los saltos que el trampolín añade o reescribe llevan la forma exacta que hace falta
para que Windows sepa deshacer la pila si un hilo se detiene justo ahí: con un prefijo
los que se dan con la pila todavía reservada, y sin él los que siguen a una dirección
de retorno recién apilada.

### Revisión

El código de ganchos pasó una revisión independiente con tres enfoques (recolocación
de instrucciones, desenrollado de pila y ciclo de vida), y cada hallazgo lo comprobó
un segundo revisor intentando refutarlo. Se confirmaron ocho defectos, todos
corregidos y con una prueba que los cubre salvo el último:

- una función de tamaño desconocido se daba por terminada un byte antes de tiempo, o
  sin contar los saltos de las instrucciones movidas, y un salto entrante quedaba sin
  ver (dos defectos, los dos graves);
- un bucle que vuelve al inicio exacto de la función pasaba por el gancho en cada
  vuelta: ahora esas funciones se rechazan;
- tres formas de salto en el trampolín dejaban a Windows sin poder deshacer la pila si
  un hilo se detenía en ellas;
- la búsqueda de sitio para la zona por debajo del módulo solo cubría unos 390 MiB de
  los 2 GiB posibles;
- un fallo de memoria justo después de poner un gancho lo dejaba sin registrar.

### Límites conocidos del gestor de ganchos

1. **Instalar no es seguro en marcha.** Reescribe código: se hace antes de que el
   módulo ejecute, o cuando ningún hilo está en esa función. Conmutar sí lo es.
2. **Saltos entrantes: solo los directos.** Se rechaza un gancho si otra instrucción de
   la función salta a los bytes movidos o a su propio inicio. No se ven los saltos por
   tabla ni por registro, y si la lectura del cuerpo tropieza con datos la búsqueda
   queda a medias.
3. **Un fallo dentro de una instrucción movida** ocurre en el trampolín. Windows sabe
   deshacer ese marco, pero no consulta los manejadores de la función original para
   ese punto.
4. **Las llamadas movidas vuelven a una dirección que el procesador no espera.** Cuesta
   una predicción fallada por llamada y es incompatible con la pila en la sombra del
   procesador, que no se usa.
5. **La sonda no mide tiempo.** Cuenta llamadas y hasta 64 llamadores distintos. No
   guarda la mitad alta de los registros de 256 bits.
6. **Las funciones de menos de 5 bytes no se enganchan.** Tampoco las que tienen entre
   sus primeros bytes una llamada indirecta a través de `rsp` o con prefijos.

### Límites conocidos del cargador

1. **Nada del juego se ha inicializado.** Los puntos de entrada del ejecutable y de
   sus bibliotecas, sus avisos TLS y sus constructores globales no se han llamado. La
   copia cargada sirve para leerla, engancharla y llamar a funciones que no dependan
   de ese arranque. Arrancarla es la fase 5.
2. **"A Windows" no quiere decir "correcta".** Las reglas mandan a Windows familias
   enteras de bibliotecas. La función existe, pero algunas no responden como en la
   consola (rutas de ficheros, quién es el ejecutable del proceso, cuántos núcleos
   hay). Cada una de esas necesita su regla y su implementación propia.
3. **Las importaciones de datos van sin pasarela.** Si lo importado es una variable y
   no una función, la casilla apunta al dato: no se puede contar ni sustituir.
4. **El código de sustitución de una instrucción no hereda el manejador de la
   función.** Windows sabe recorrer la pila desde ahí, pero una excepción que ocurra
   justo dentro no la captura un `try` de esa función.
5. **Solo se reescribe lo seguro.** Se deja sin tocar, y listada, una instrucción de
   un tramo que no se decodifica entero, una que no deja sitio para el salto, o una a
   cuyos bytes siguientes entra otro salto. Los saltos entrantes solo se buscan en el
   mismo tramo y solo los directos.
6. **El sustituto de `insertq` sale de la documentación del procesador.** No se ha
   podido comparar con un procesador que tenga la instrucción. Solo cubre la forma con
   los dos números escritos en la propia instrucción.
7. **Los recorridos de pila rápidos de Windows no atraviesan el código de la capa.**
   El reparto de excepciones sí lo atraviesa, que es lo que hace falta; las
   herramientas que capturan pilas por el camino rápido se quedan en la pasarela.
8. **El plan de direcciones solo aparta la imagen del juego.** Las zonas grandes que
   el juego pida al arrancar todavía no se conocen.
9. **La búsqueda de instrucciones se repite en cada carga.** Son un par de segundos;
   no se guarda en la carpeta local.

### Límites conocidos de la base de funciones

1. **Las funciones hoja no figuran en la tabla.** La lista de funciones sale de la
   información de desenrollado del ejecutable, y una función que ni reserva pila ni
   llama a nadie no la necesita. Esas funciones no tienen fila, ni tamaño, ni huella, y
   la herramienta no deja ponerles nombre. Suelen ser pequeñas: saltos de despacho y
   lectores de un campo. El gestor de ganchos sí puede engancharlas, porque delimita la
   función leyendo sus instrucciones.
2. **La huella no sobrevive a una actualización del juego.** Tapa los bytes que el
   cargador reescribe al mover la imagen, que es lo que hace falta para comparar el
   fichero con la memoria, pero no las distancias relativas a otras funciones y datos.
   Queda aceptado: el proyecto trabaja con una sola versión (sección 5, punto 7).
3. **La huella describe el código original.** El pase de instrucciones cambia bytes
   antes de ejecutar; el cargador le pasa al gestor de ganchos los bytes originales de
   cada trozo, y la huella se calcula con ellos.
