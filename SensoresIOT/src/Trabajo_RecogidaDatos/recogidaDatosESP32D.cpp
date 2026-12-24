#include <Arduino.h>
#include <ArduinoBLE.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <Wire.h>

// === CONFIGURACIÓN DE LA GRABACIÓN ===
const int FRECUENCIA_HZ = 50;           // 50 muestras por segundo
const int DURACION_SEGUNDOS = 3;        // 3 segundos exactos por toma
const int TOTAL_MUESTRAS = FRECUENCIA_HZ * DURACION_SEGUNDOS;
const unsigned long INTERVALO_MS = 1000 / FRECUENCIA_HZ;

// LED integrado en la placa ESP32-D (GPIO 2)
const int LED_PIN = 2;

// Servicio y características BLE (idénticos a capturador_nano33ble.html)
BLEService imuService("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
BLECharacteristic rxChar("6E400002-B5A3-F393-E0A9-E50E24DCCA9E", BLEWrite | BLEWriteWithoutResponse, 16);
BLECharacteristic txChar("6E400003-B5A3-F393-E0A9-E50E24DCCA9E", BLENotify, 28);

// Paquete binario de 28 bytes: timestamp (4B) + 3 accel (12B) + 3 gyro (12B)
struct __attribute__((packed)) PaqueteIMU {
  uint32_t timestamp_ms;
  float ax, ay, az;
  float gx, gy, gz;
};

Adafruit_MPU6050 mpu;

bool grabando = false;
int muestrasEnviadas = 0;
unsigned long tiempoInicio = 0;
unsigned long ultimoMuestreo = 0;

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Inicializar I2C en SDA=21, SCL=22
  Wire.begin(21, 22);

  if (!mpu.begin()) {
    Serial.println("ERROR: No se detecta el MPU6050. Revisa SDA(21), SCL(22), 3V3 y GND.");
    while (1) {
      digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      delay(100); // Parpadeo rápido = fallo en sensor
    }
  }

  // Configurar rangos estándar similares al LSM9DS1 del Nano 33 BLE
  mpu.setAccelerometerRange(MPU6050_RANGE_4_G);
  mpu.setGyroRange(MPU6050_RANGE_500_DEG);
  mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);

  if (!BLE.begin()) {
    Serial.println("ERROR: Fallo al iniciar BLE.");
    while (1) {
      digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      delay(300); // Parpadeo lento = fallo en BLE
    }
  }

  // Configuración BLE validada (sin saturar el paquete de 31 bytes)
  BLE.setDeviceName("Nano33BLE_IMU");
  BLE.setLocalName("Nano33BLE_IMU");

  imuService.addCharacteristic(rxChar);
  imuService.addCharacteristic(txChar);
  BLE.addService(imuService);

  BLE.setConnectionInterval(0x0006, 0x000C);
  BLE.advertise();

  Serial.println("MPU6050 y BLE listos. Buscame como: Nano33BLE_IMU");
}

void loop() {
  BLEDevice central = BLE.central();

  if (central) {
    Serial.print("Conectado a: ");
    Serial.println(central.address());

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
          digitalWrite(LED_PIN, HIGH); // LED azul encendido = grabando
          Serial.println("Grabando datos reales del MPU6050...");
        }
      }

      // 2. Capturar y enviar datos reales durante 3 segundos
      if (grabando) {
        unsigned long ahora = millis();

        if (ahora - ultimoMuestreo >= INTERVALO_MS) {
          ultimoMuestreo += INTERVALO_MS;

          sensors_event_t a, g, temp;
          mpu.getEvent(&a, &g, &temp);

          PaqueteIMU pkt;
          pkt.timestamp_ms = ahora - tiempoInicio;
          
          // Aceleración en m/s²
          pkt.ax = a.acceleration.x;
          pkt.ay = a.acceleration.y;
          pkt.az = a.acceleration.z;

          // Giroscopio convertido de rad/s a deg/s
          pkt.gx = g.gyro.x * 57.2957795f;
          pkt.gy = g.gyro.y * 57.2957795f;
          pkt.gz = g.gyro.z * 57.2957795f;

          if (txChar.subscribed()) {
            txChar.writeValue((uint8_t*)&pkt, sizeof(pkt));
          }

          muestrasEnviadas++;

          // 3. Finalizar al llegar a las 150 muestras
          if (muestrasEnviadas >= TOTAL_MUESTRAS) {
            grabando = false;
            digitalWrite(LED_PIN, LOW);
            delay(20);
            const char fin[4] = {'D', 'O', 'N', 'E'};
            txChar.writeValue((uint8_t*)fin, 4);
            Serial.println("Toma completada (DONE)");
          }
        }
      }
    }

    grabando = false;
    digitalWrite(LED_PIN, LOW);
    Serial.println("Desconectado");
  }
}