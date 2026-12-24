#include <ArduinoBLE.h>
#include <Arduino_BMI270_BMM150.h> // Si tu placa es Rev2, cambia esta línea por: #include <Arduino_BMI270_BMM150.h>

// === CONFIGURACIÓN DE LA GRABACIÓN ===
const int FRECUENCIA_HZ = 50;           // 50 muestras por segundo
const int DURACION_SEGUNDOS = 3;        // 3 segundos exactos por toma (cámbialo si quieres)
const int TOTAL_MUESTRAS = FRECUENCIA_HZ * DURACION_SEGUNDOS;
const unsigned long INTERVALO_MS = 1000 / FRECUENCIA_HZ;

// Servicio y características BLE (coinciden con capturador_nano33ble.html)
BLEService imuService("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
BLECharacteristic rxChar("6E400002-B5A3-F393-E0A9-E50E24DCCA9E", BLEWrite | BLEWriteWithoutResponse, 16);
BLECharacteristic txChar("6E400003-B5A3-F393-E0A9-E50E24DCCA9E", BLENotify, 28);

// Paquete binario de 28 bytes: timestamp (4B) + 3 accel (12B) + 3 gyro (12B)
struct __attribute__((packed)) PaqueteIMU {
  uint32_t timestamp_ms;
  float ax, ay, az;
  float gx, gy, gz;
};

bool grabando = false;
int muestrasEnviadas = 0;
unsigned long tiempoInicio = 0;
unsigned long ultimoMuestreo = 0;
float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0;

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);

  // Sin while(!Serial) para que arranque con batería sin PC
  if (!IMU.begin()) {
    while (1) { digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN)); delay(100); }
  }
  if (!BLE.begin()) {
    while (1) { digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN)); delay(300); }
  }

  BLE.setLocalName("Nano33BLE_IMU");
  BLE.setDeviceName("Nano33BLE_IMU");
  BLE.setAdvertisedService(imuService);

  imuService.addCharacteristic(rxChar);
  imuService.addCharacteristic(txChar);
  BLE.addService(imuService);

  // Intervalo de conexión rápido (7.5 ms - 15 ms) para no perder muestras
  BLE.setConnectionInterval(0x0006, 0x000C);
  BLE.advertise();
}

void loop() {
  BLEDevice central = BLE.central();

  if (central) {
    while (central.connected()) {
      // 1. Escuchar orden de inicio ('S') desde la web
      if (rxChar.written()) {
        uint8_t cmd = 0;
        rxChar.readValue(cmd);
        if (cmd == 'S' && !grabando) {
          grabando = true;
          muestrasEnviadas = 0;
          tiempoInicio = millis();
          ultimoMuestreo = tiempoInicio - INTERVALO_MS;
          digitalWrite(LED_BUILTIN, HIGH); // LED encendido = grabando
        }
      }

      // 2. Capturar y enviar datos durante la duración exacta
      if (grabando) {
        unsigned long ahora = millis();

        if (ahora - ultimoMuestreo >= INTERVALO_MS) {
          ultimoMuestreo += INTERVALO_MS;

          if (IMU.accelerationAvailable()) IMU.readAcceleration(ax, ay, az);
          if (IMU.gyroscopeAvailable())    IMU.readGyroscope(gx, gy, gz);

          PaqueteIMU pkt;
          pkt.timestamp_ms = ahora - tiempoInicio;
          // Aceleración en m/s² (estándar Edge Impulse) y giroscopio en deg/s
          pkt.ax = ax * 9.80665f;
          pkt.ay = ay * 9.80665f;
          pkt.az = az * 9.80665f;
          pkt.gx = gx;
          pkt.gy = gy;
          pkt.gz = gz;

          if (txChar.subscribed()) {
            txChar.writeValue((uint8_t*)&pkt, sizeof(pkt));
          }

          muestrasEnviadas++;

          // 3. Finalizar al llegar al total exacto de muestras
          if (muestrasEnviadas >= TOTAL_MUESTRAS) {
            grabando = false;
            digitalWrite(LED_BUILTIN, LOW);
            delay(20);
            const char fin[4] = {'D', 'O', 'N', 'E'};
            txChar.writeValue((uint8_t*)fin, 4);
          }
        }
      }
    }
    grabando = false;
    digitalWrite(LED_BUILTIN, LOW);
  }
}