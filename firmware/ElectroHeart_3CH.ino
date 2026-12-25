#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

// =====================================================
// ELECTROHEART - ESP32-WROOM - THREE CHANNEL PCG
// BLE ONLY | RAW ANALOG DATA | 2000 SAMPLES/SECOND
// =====================================================
// Keep 20 sample frames in each BLE notification.
// 20 * 8 bytes = 160 bytes; this requires negotiated ATT MTU >= 163.
// BLEDevice::setMTU(185) requests enough room. If the central cannot
// negotiate this MTU, use the 16-byte fallback firmware packet mode.

static constexpr uint8_t MIC_LEFT=34, MIC_CENTRE=35, MIC_RIGHT=32;
static constexpr uint8_t DO_LEFT=14, DO_CENTRE=27, DO_RIGHT=26;
static constexpr uint32_t SAMPLE_RATE=2000;
static constexpr uint32_t SAMPLE_PERIOD_US=1000000UL/SAMPLE_RATE;
static const char* DEVICE_NAME="ElectroHeart-BLE";
static const char* SERVICE_UUID="6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char* TX_UUID="6e400003-b5a3-f393-e0a9-e50e24dcca9e";

static constexpr size_t FRAME_SIZE=8;
static constexpr size_t FRAMES_PER_PACKET=20;
static constexpr size_t PACKET_SIZE=FRAME_SIZE*FRAMES_PER_PACKET;

struct DataPacket { uint8_t bytes[PACKET_SIZE]; };
static QueueHandle_t packetQueue=nullptr;
static BLECharacteristic* txCharacteristic=nullptr;
static volatile bool clientConnected=false;
static volatile uint32_t droppedPackets=0;
static volatile uint32_t sentPackets=0;

static inline void put16(uint8_t* p,uint16_t value){
  p[0]=(uint8_t)(value&0xFF);
  p[1]=(uint8_t)((value>>8)&0xFF);
}

class ServerCallbacks: public BLEServerCallbacks {
  void onConnect(BLEServer* server) override {
    clientConnected=true;
    Serial.println("BLE central connected");
  }
  void onDisconnect(BLEServer* server) override {
    clientConnected=false;
    Serial.println("BLE central disconnected; advertising restarted");
    BLEDevice::startAdvertising();
  }
};

void acquisitionTask(void* parameter){
  DataPacket packet;
  size_t position=0;
  uint32_t nextSample=micros();

  for(;;){
    nextSample+=SAMPLE_PERIOD_US;
    while((int32_t)(micros()-nextSample)<0) taskYIELD();

    const uint16_t left=(uint16_t)analogRead(MIC_LEFT);
    const uint16_t centre=(uint16_t)analogRead(MIC_CENTRE);
    const uint16_t right=(uint16_t)analogRead(MIC_RIGHT);

    packet.bytes[position++]=0xA5;
    packet.bytes[position++]=0x5A;
    put16(&packet.bytes[position],left); position+=2;
    put16(&packet.bytes[position],centre); position+=2;
    put16(&packet.bytes[position],right); position+=2;

    if(position==PACKET_SIZE){
      if(clientConnected && packetQueue){
        if(xQueueSend(packetQueue,&packet,0)!=pdTRUE) droppedPackets++;
      }
      position=0;
    }
  }
}

void bleTransmitTask(void* parameter){
  DataPacket packet;
  for(;;){
    if(xQueueReceive(packetQueue,&packet,portMAX_DELAY)==pdTRUE){
      if(clientConnected && txCharacteristic){
        txCharacteristic->setValue(packet.bytes,PACKET_SIZE);
        txCharacteristic->notify();
        sentPackets++;
      }
    }
  }
}

void setup(){
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("ElectroHeart 3-channel BLE booting");

  analogReadResolution(12);
  analogSetPinAttenuation(MIC_LEFT,ADC_11db);
  analogSetPinAttenuation(MIC_CENTRE,ADC_11db);
  analogSetPinAttenuation(MIC_RIGHT,ADC_11db);
  pinMode(DO_LEFT,INPUT);
  pinMode(DO_CENTRE,INPUT);
  pinMode(DO_RIGHT,INPUT);

  packetQueue=xQueueCreate(4,sizeof(DataPacket));
  if(!packetQueue){
    Serial.println("ERROR: packet queue allocation failed");
    while(true) delay(1000);
  }

  BLEDevice::init(DEVICE_NAME);
  BLEDevice::setMTU(185);
  BLEServer* server=BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  BLEService* service=server->createService(SERVICE_UUID);
  txCharacteristic=service->createCharacteristic(
    TX_UUID,
    BLECharacteristic::PROPERTY_READ|BLECharacteristic::PROPERTY_NOTIFY
  );
  txCharacteristic->addDescriptor(new BLE2902());
  service->start();

  BLEAdvertising* advertising=BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  advertising->setScanResponse(true);
  advertising->setMinPreferred(0x06);
  advertising->setMaxPreferred(0x12);
  BLEDevice::startAdvertising();

  Serial.println("BLE name: ElectroHeart-BLE");
  Serial.println("Service and notify characteristic ready");
  Serial.println("ADC pins: 34 LEFT, 35 CENTRE, 32 RIGHT");
  Serial.println("Sampling: 2000 Hz; packet: 160 bytes / 20 frames");
  Serial.println("Central must negotiate ATT MTU >= 163 for 160-byte notifications");

  const BaseType_t acquisitionOk=xTaskCreatePinnedToCore(
    acquisitionTask,"PCG_Acquisition",4096,nullptr,3,nullptr,1
  );
  const BaseType_t transmitOk=xTaskCreatePinnedToCore(
    bleTransmitTask,"BLE_Transmission",4096,nullptr,2,nullptr,0
  );
  if(acquisitionOk!=pdPASS || transmitOk!=pdPASS){
    Serial.println("ERROR: FreeRTOS task creation failed");
    while(true) delay(1000);
  }
  Serial.println("ElectroHeart ready; connect from the HTTPS dashboard");
}

void loop(){
  static uint32_t lastReport=0;
  const uint32_t now=millis();
  if(now-lastReport>=5000){
    lastReport=now;
    Serial.printf("BLE client: %s | notifications queued/sent: %lu | dropped queue packets: %lu\n",
      clientConnected?"YES":"NO",(unsigned long)sentPackets,(unsigned long)droppedPackets);
  }
  delay(20);
}
