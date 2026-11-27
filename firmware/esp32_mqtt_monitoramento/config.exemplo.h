#pragma once

// Copie para config.local.h nesta mesma pasta e preencha. O arquivo local e ignorado pelo Git.
constexpr char WIFI_NOME[] = "NOME_DO_WIFI_2_4_GHZ";
constexpr char WIFI_SENHA[] = "SENHA_DO_WIFI";
constexpr char MQTT_HOST[] = "broker.mqtt.cool";
constexpr uint16_t MQTT_PORTA = 1883;
constexpr char MQTT_PREFIXO[] = "senai/mateu-horta-7c91";
constexpr char DISPOSITIVO_ID[] = "COLE_O_UUID_DO_DISPOSITIVO_FISICO";
constexpr char ZONA_ID[] = "COLE_O_UUID_DA_ZONA";

// Pontos medios dos intervalos fornecidos pelo usuario. Conferir na montagem atual.
constexpr float SOLO_SECO_ADC = 2898.0f;
constexpr float SOLO_MOLHADO_ADC = 1457.0f;
