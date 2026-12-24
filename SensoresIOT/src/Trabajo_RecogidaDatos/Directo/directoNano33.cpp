#include <Arduino.h>
#include <ArduinoBLE.h>
#include <Arduino_BMI270_BMM150.h> // Si es Nano 33 BLE v1 usa <Arduino_LSM9DS1.h>
#include <TrabajoSensoresIOT_inferencing.h> // 

// UUIDs que coinciden con el HTML
BLEService mlService("19b10000-e8f2-537e-4f6c-d104768a1214");
BLEStringCharacteristic predChar(
  "19b10001-e8f2-537e-4f6c-d104768a1214",
  BLERead | BLENotify,
  180
);

float buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE] = { 0 };
bool buffer_lleno = false;
size_t muestras_leidas = 0;

// --- Parámetros del disparador (Trigger) ---
const float UMBRAL_PICO = 22.0f;          // m/s^2 (reposo ~9.8, andar ~13-15, golpeo/salto >22)
const unsigned long COOLDOWN_MS = 1000;   // 1s de espera tras un golpeo/salto
const int MUESTRAS_DESPUES = 35;          // ~0.7s a 50Hz para capturar el acompañamiento
const unsigned long INTERVALO_CONTINUO_MS = 800; // Envía estado continuo cada 0.8s

bool capturando_pico = false;
int contador_despues = 0;
unsigned long ultimo_evento_ms = 0;
unsigned long ultima_inf_continua_ms = 0;

// Función auxiliar que ejecuta la red neuronal y manda el JSON por BLE
void ejecutarYEnviarBLE() {
  signal_t signal;
  numpy::signal_from_buffer(buffer, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &signal);

  ei_impulse_result_t result = { 0 };
  EI_IMPULSE_ERROR err = run_classifier(&signal, &result, false);

  if (err != EI_IMPULSE_OK) {
    Serial.print("Error en inferencia: ");
    Serial.println(err);
    return;
  }

  // Buscar Top-3 de Softmax
  int i1 = 0, i2 = 1, i3 = 2;
  float v1 = -1.0f, v2 = -1.0f, v3 = -1.0f;

  for (size_t ix = 0; ix < EI_CLASSIFIER_LABEL_COUNT; ix++) {
    float v = result.classification[ix].value;
    if (v > v1) {
      v3 = v2; i3 = i2;
      v2 = v1; i2 = i1;
      v1 = v;  i1 = ix;
    } else if (v > v2) {
      v3 = v2; i3 = i2;
      v2 = v;  i2 = ix;
    } else if (v > v3) {
      v3 = v;  i3 = ix;
    }
  }

  // Construir JSON ligero para el HTML
  String json = "{";
  json += "\"t1\":\"" + String(result.classification[i1].label) + "\",";
  json += "\"v1\":" + String(v1 * 100.0f, 1) + ",";
  json += "\"t2\":\"" + String(result.classification[i2].label) + "\",";
  json += "\"v2\":" + String(v2 * 100.0f, 1) + ",";
  json += "\"t3\":\"" + String(result.classification[i3].label) + "\",";
  json += "\"v3\":" + String(v3 * 100.0f, 1) + ",";
  json += "\"dsp\":" + String(result.timing.dsp) + ",";
  json += "\"nn\":" + String(result.timing.classification);
  json += "}";

  predChar.writeValue(json);
  Serial.println(json);
}

void setup() {
  Serial.begin(115200);
  if (!IMU.begin()) {
    Serial.println("ERROR: No se pudo iniciar la IMU");
    while (1);
  }
  if (!BLE.begin()) {
    Serial.println("ERROR: No se pudo iniciar BLE");
    while (1);
  }

  BLE.setLocalName("BLE_JUG_10");
  BLE.setAdvertisedService(mlService);
  mlService.addCharacteristic(predChar);
  BLE.addService(mlService);
  BLE.advertise();

  Serial.println("Arduino listo y anunciandose por BLE como BLE_JUG_10...");
}

void loop() {
  BLEDevice central = BLE.central();

  if (central) {
    Serial.print("Conectado a: ");
    Serial.println(central.address());

    while (central.connected()) {
      float ax, ay, az, gx, gy, gz;

      if (IMU.accelerationAvailable() && IMU.gyroscopeAvailable()) {
        IMU.readAcceleration(ax, ay, az);
        IMU.readGyroscope(gx, gy, gz);

        // Convertir acelerómetro de G a m/s^2 (quita * 9.80665f si entrenaste en G)
        ax *= 9.80665f;
        ay *= 9.80665f;
        az *= 9.80665f;

        float a_mag = sqrt(ax * ax + ay * ay + az * az);

        // Desplazar buffer circular 1 muestra (6 ejes) hacia la izquierda
        memmove(buffer, buffer + 6, (EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 6) * sizeof(float));
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 6] = ax;
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 5] = ay;
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 4] = az;
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 3] = gx;
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 2] = gy;
        buffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 1] = gz;

        muestras_leidas++;
        if (muestras_leidas >= (EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE / 6)) {
          buffer_lleno = true;
        }

        if (!buffer_lleno) continue;

        unsigned long ahora = millis();

        // 1. Disparador por pico (golpeo o salto)
        if (!capturando_pico && a_mag > UMBRAL_PICO && (ahora - ultimo_evento_ms > COOLDOWN_MS)) {
          capturando_pico = true;
          contador_despues = 0;
          Serial.println(">>> Pico detectado, capturando cierre del gesto...");
        }

        // 2. Terminar de capturar el "despues" y clasificar el evento centrado
        if (capturando_pico) {
          contador_despues++;
          if (contador_despues >= MUESTRAS_DESPUES) {
            capturando_pico = false;
            ultimo_evento_ms = ahora;
            ultima_inf_continua_ms = ahora;
            ejecutarYEnviarBLE();
          }
        }
        // 3. Si no hay pico, enviar estado continuo cada 0.8s (estatico/andar/correr)
        else if (ahora - ultima_inf_continua_ms >= INTERVALO_CONTINUO_MS) {
          ultima_inf_continua_ms = ahora;
          ejecutarYEnviarBLE();
        }
      }
    }

    Serial.println("Desconectado del navegador.");
  }
}