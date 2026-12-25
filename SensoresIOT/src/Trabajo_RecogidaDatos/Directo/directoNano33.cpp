#include <Arduino.h>
#include <ArduinoBLE.h>
#include <Arduino_BMI270_BMM150.h> 
#include <TrabajoSensoresIOT_inferencing.h>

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

// --- PARÁMETROS DE BLINDAJE (Ajusta si hace falta mirando el Monitor Serie) ---
const float UMBRAL_PICO_DISPARO   = 26.0f;  // m/s^2 para disparar captura de golpeo/salto
const float UMBRAL_ENERGIA_EVENTO = 22.0f;  // m/s^2 mínimo REAL para aceptar un golpeo/salto
const float UMBRAL_REPOSO_MAX     = 12.2f;  // m/s^2 (reposo real ~9.8; <12.2 es quieto)
const float CONFIANZA_MIN_EVENTO  = 0.65f;  // 65% mínimo para golpeos/saltos/riesgo
const unsigned long COOLDOWN_MS   = 1800;   // 1.8s de bloqueo tras impacto (evita falso tacón)
const int MUESTRAS_DESPUES        = 70;     // ~0.7s a 50Hz para capturar final del gesto
const unsigned long INTERVALO_CONTINUO_MS = 900; // Actualización de estático/andar/correr

bool capturando_pico = false;
int contador_despues = 0;
unsigned long ultimo_evento_ms = 0;
unsigned long ultima_inf_continua_ms = 0;

// Devuelve true si la etiqueta es un evento impulsivo (no continuo)
bool esEventoImpulsivo(String label) {
  label.toLowerCase();
  return (label == "golpe_seco" || label == "interior" || label == "empeine" ||
          label == "exterior"   || label == "tacon"    || label == "salto"   ||
          label == "elongacion" || label == "desequilibrio");
}

// Calcula el pico máximo de aceleración (m/s^2) presente en todo el buffer actual
float calcularPicoMaxVentana() {
  float pico_max = 0.0f;
  for (size_t i = 0; i < EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE; i += 6) {
    float ax = buffer[i];
    float ay = buffer[i + 1];
    float az = buffer[i + 2];
    float mag = sqrt(ax * ax + ay * ay + az * az);
    if (mag > pico_max) pico_max = mag;
  }
  return pico_max;
}

void enviarJSON(String t1, float v1, String t2, float v2, String t3, float v3, int dsp, int nn) {
  String json = "{";
  json += "\"t1\":\"" + t1 + "\",";
  json += "\"v1\":" + String(v1 * 100.0f, 1) + ",";
  json += "\"t2\":\"" + t2 + "\",";
  json += "\"v2\":" + String(v2 * 100.0f, 1) + ",";
  json += "\"t3\":\"" + t3 + "\",";
  json += "\"v3\":" + String(v3 * 100.0f, 1) + ",";
  json += "\"dsp\":" + String(dsp) + ",";
  json += "\"nn\":" + String(nn);
  json += "}";

  predChar.writeValue(json);
  Serial.println(json);
}

void ejecutarInferenciaFiltrada(bool es_disparo_por_pico) {
  float pico_max = calcularPicoMaxVentana();

  // COMPUERTA 1: Si está completamente quieto, NI SIQUIERA ejecutamos la red neuronal
  // (elimina al 100% los falsos "golpe_seco" por ruido en reposo)
  if (!es_disparo_por_pico && pico_max < UMBRAL_REPOSO_MAX) {
    enviarJSON("estatico", 0.99f, "andar", 0.01f, "correr", 0.00f, 0, 0);
    return;
  }

  signal_t signal;
  numpy::signal_from_buffer(buffer, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &signal);

  ei_impulse_result_t result = { 0 };
  if (run_classifier(&signal, &result, false) != EI_IMPULSE_OK) {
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

  String t1 = String(result.classification[i1].label);
  String t2 = String(result.classification[i2].label);
  String t3 = String(result.classification[i3].label);

  // COMPUERTA 2: Si la red predice un golpeo/salto/riesgo...
  if (esEventoImpulsivo(t1)) {
    // ...exigimos energía física real (pico > 22 m/s^2) y alta confianza (>= 80%)
    if (pico_max < UMBRAL_ENERGIA_EVENTO || v1 < CONFIANZA_MIN_EVENTO) {
      Serial.print("Evento descartado (ruido/transicion): ");
      Serial.print(t1); Serial.print(" | pico="); Serial.print(pico_max);
      Serial.print(" | conf="); Serial.println(v1);
      return; // No lo enviamos al HTML
    }
  }
  Serial.print("PICO="); Serial.print(pico_max);
  Serial.print(" | T1="); Serial.print(t1); Serial.print("("); Serial.print(v1 * 100, 1);
  Serial.print("%) | T2="); Serial.print(t2); Serial.print("("); Serial.print(v2 * 100, 1);
  Serial.println("%)");

  // Si pasó todos los filtros, enviamos al HTML
  enviarJSON(t1, v1, t2, v2, t3, v3, result.timing.dsp, result.timing.classification);
}

void setup() {
  Serial.begin(115200);
  if (!IMU.begin()) { Serial.println("ERROR IMU"); while (1); }
  if (!BLE.begin()) { Serial.println("ERROR BLE"); while (1); }

  BLE.setLocalName("BLE_JUG_10");
  BLE.setAdvertisedService(mlService);
  mlService.addCharacteristic(predChar);
  BLE.addService(mlService);
  BLE.advertise();
  Serial.println("Arduino blindado listo: BLE_JUG_10");
}

void loop() {
  BLEDevice central = BLE.central();
  if (!central) return;

  while (central.connected()) {
    float ax, ay, az, gx, gy, gz;

    if (IMU.accelerationAvailable() && IMU.gyroscopeAvailable()) {
      IMU.readAcceleration(ax, ay, az);
      IMU.readGyroscope(gx, gy, gz);

      // Convertir a m/s^2 (quita * 9.80665f si entrenaste en G)
      ax *= 9.80665f;
      ay *= 9.80665f;
      az *= 9.80665f;

      float a_mag = sqrt(ax * ax + ay * ay + az * az);

      // Desplazar buffer circular 1 muestra (6 ejes)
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

      // Si estamos en periodo de cooldown tras un golpeo, ignoramos el retroceso
      bool en_cooldown = (ahora - ultimo_evento_ms) < COOLDOWN_MS;

      // 1. Disparador por pico real (solo si no estamos en cooldown)
      if (!capturando_pico && !en_cooldown && a_mag > UMBRAL_PICO_DISPARO) {
        capturando_pico = true;
        contador_despues = 0;
        Serial.print(">>> Pico real detectado: "); Serial.println(a_mag);
      }

      // 2. Terminar captura centrada y clasificar
      if (capturando_pico) {
        contador_despues++;
        if (contador_despues >= MUESTRAS_DESPUES) {
          capturando_pico = false;
          ultimo_evento_ms = ahora;
          ultima_inf_continua_ms = ahora;
          ejecutarInferenciaFiltrada(true);
        }
      }
      // 3. Estado continuo (solo cuando NO hay pico ni cooldown)
      else if (!en_cooldown && (ahora - ultima_inf_continua_ms >= INTERVALO_CONTINUO_MS)) {
        ultima_inf_continua_ms = ahora;
        ejecutarInferenciaFiltrada(false);
      }
    }
  }
}