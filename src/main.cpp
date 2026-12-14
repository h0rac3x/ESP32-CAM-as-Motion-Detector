#include "esp_camera.h"
#include <Arduino.h>
#include <stdint.h>
#include <stdlib.h>
#include "connectivity.h"

#include <esp_heap_caps.h> //

// Pinout standard AI Thinker ESP32-CAM
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22
//#define LED_GPIO_NUM 4

//costants of the frame
static const size_t FRAME_W = 96;
static const size_t FRAME_H = 96;
static const size_t FRAME_BYTES = FRAME_W * FRAME_H;

//thresholds and values to set precision

static const uint8_t PIXEL_DIFF_THRESHOLD = 30; // minimum difference between two pixels to consider them different
static const uint16_t PIXEL_COUNT_THRESHOLD = 125; // minimum number of different pixels to consider the frame as an event

static const uint8_t MIN_ZONE_DELTA = 4;  // minimum difference between the average values of a section of the frame to consider it as a possible event
static const uint16_t RATIO_NUM = 27; // 27 / 20 = 1.35x factor of difference between the average values of a section of the frame to consider it an event
static const uint16_t RATIO_DEN = 20;

static const unsigned int GRID_POWER_X = 3; // 2^2 = 4x4 grid - 2^3 = 8x8 grid ecc..
static const size_t GRID_SIDE = static_cast<size_t>(1U) << GRID_POWER_X;
static const size_t NUM_ZONES = GRID_SIDE * GRID_SIDE;

//buffer of the frame of reference 
static uint8_t prev_frame[FRAME_BYTES];
static bool has_prev_frame = false;

struct Stats{
  uint8_t mean_current[NUM_ZONES];
  uint8_t mean_old[NUM_ZONES];
  uint8_t diff_mean[NUM_ZONES];
  
  uint32_t counter_diff;
};

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(10000);
  while (!Serial) {}
  connectivity_init();

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_GRAYSCALE;
  config.frame_size = FRAMESIZE_96X96;
  config.jpeg_quality = 12;
  config.fb_count = 1;
  config.fb_location = CAMERA_FB_IN_DRAM;
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;


  if (esp_camera_init(&config) != ESP_OK) {
    Serial.println("Error initializing camera");
    connectivity_set_sensor_ok(false);
    return;
  }
  Serial.println("Initiating!");
  delay(5000);
  Serial.println("Ready!");

  
}

bool compute_fused_zone_stats(const uint8_t *curr_base,const uint8_t *prev_base,size_t width,size_t height,Stats *out_stats) {
  if (!curr_base || !prev_base || !out_stats || width == 0 || height == 0) {
    return false;
  }
  if ((width % GRID_SIDE) != 0 || (height % GRID_SIDE) != 0) {
    return false;
  }

  uint32_t count_different_pixel = 0;

  const size_t cell_w = width / GRID_SIDE;        // dividing the frame in section
  const size_t cell_h = height / GRID_SIDE;       // each section has an average value
  const size_t cell_pixels = cell_w * cell_h;     // in this way it's easy to spot a high difference from the old frame in a small section of the frame
  const size_t row_stride = width; // 1 pixel = 1 byte

  for (size_t gy = 0; gy < GRID_SIDE; ++gy) { // for each y section of the frame 
    const size_t y_offset = gy * cell_h * row_stride;

    for (size_t gx = 0; gx < GRID_SIDE; ++gx) { // for ech x secrion of the subframe
      const size_t cell_offset = y_offset + (gx * cell_w);
      const uint8_t *curr_origin = curr_base + cell_offset;
      const uint8_t *prev_origin = prev_base + cell_offset;

      uint32_t curr_sum = 0;
      uint32_t prev_sum = 0;

      for (size_t ry = 0; ry < cell_h; ++ry) {  //calculations made frame by frame
        const size_t row_offset = ry * row_stride;
        const uint8_t *c_ptr = curr_origin + row_offset;
        const uint8_t *p_ptr = prev_origin + row_offset;
        const uint8_t *c_end = c_ptr + cell_w;

        while (c_ptr < c_end) {
          if(abs(*c_ptr-*p_ptr)>=PIXEL_DIFF_THRESHOLD){
            count_different_pixel++;
          }

          //sum used for the average value of the section
          curr_sum += *c_ptr++;
          prev_sum += *p_ptr++;
          

        }
      }
      const size_t zone_idx = (gy * GRID_SIDE) + gx; //index of the frame section

      const uint8_t c_mean = static_cast<uint8_t>(curr_sum / cell_pixels);
      const uint8_t p_mean = static_cast<uint8_t>(prev_sum / cell_pixels);
      out_stats->mean_current[zone_idx] = c_mean;
      out_stats->mean_old[zone_idx] = p_mean;
      out_stats->diff_mean[zone_idx] = abs(c_mean - p_mean);
    }
  }
  out_stats->counter_diff=count_different_pixel;
  return true;  
}

void print_stats(Stats newstats){
  Serial.printf("Statistiche: \n");
        Serial.printf("[-] (current) means sectors: ");
        for(int i=0; i<NUM_ZONES; i++){
          Serial.printf("%u ", newstats.mean_current[i]);
        }
        Serial.printf("\n");
        Serial.printf("[-] (old) means sectors: ");
        for(int i=0; i<NUM_ZONES; i++){
          Serial.printf("%u ", newstats.mean_old[i]);
        }
        Serial.printf("\n");
        Serial.printf("[-] Difference of means: ");
        for(int i=0; i<NUM_ZONES; i++){
          Serial.printf("%u ", newstats.diff_mean[i]);
        }
        Serial.printf("\n");
        Serial.printf("[-] Different pixels: %u\n", newstats.counter_diff);
}

bool is_event_detected_in_mean(const uint8_t *mean_current, const uint8_t *mean_old) {
  if (!mean_current || !mean_old) {
    return false;
  }

  for (size_t i = 0; i < NUM_ZONES; ++i) {
    const uint8_t curr = mean_current[i];
    const uint8_t old  = mean_old[i];
    const uint8_t delta = (curr >= old) ? static_cast<uint8_t>(curr - old) : static_cast<uint8_t>(old - curr);
    if (delta < MIN_ZONE_DELTA) {
      continue;
    }
    if (curr > old) {
      if ((static_cast<uint32_t>(curr) * RATIO_DEN) >=(static_cast<uint32_t>(old) * RATIO_NUM)) {
        Serial.printf("EVENT DETECTED IN MEAN!\n");
        return true;
      }
    }
    else if (curr < old) {
      if ((static_cast<uint32_t>(curr) * RATIO_NUM) <=(static_cast<uint32_t>(old) * RATIO_DEN)) {
        Serial.printf("EVENT DETECTED IN MEAN!\n");
        return true;
      }
    }
  }

  return false;
}

bool is_event_detected_by_counter(uint32_t counter_diff){
  if(counter_diff>=PIXEL_COUNT_THRESHOLD){
    Serial.printf("EVENT DETECTED BY COUNTER!\n");
    return true;
  }
  return false;
}

void loop() {

  camera_fb_t *fb = esp_camera_fb_get();
  if(!fb){
    Serial.println("Error: Bad frame acquisition");
    connectivity_set_sensor_ok(false);
    delay(50);
    return;
  }
  connectivity_set_sensor_ok(true);

  if(fb->len == FRAME_BYTES){
    if(has_prev_frame){
      Stats newstats;
      if(compute_fused_zone_stats(fb->buf, prev_frame, fb->width, fb-> height, &newstats)){
        //print_stats(newstats); //useful for debug if needed.
        if (connectivity_is_alarm_armed() && connectivity_is_cooldown_ready()){
          if(is_event_detected_in_mean(newstats.mean_current,newstats.mean_old) || is_event_detected_by_counter(newstats.counter_diff)){
            
            connectivity_send_alert();
          }
          else{
            Serial.printf("...\n");
          }
        }
      }
      else{Serial.printf("ERROR: compute_fused_zone_stats() failed!\n");}
      //print_memory_info(); useful for debug if needed.
      //delay(1000); useful for debug if needed.
    }
    

    memcpy(prev_frame, fb->buf, FRAME_BYTES);
    has_prev_frame=true;
  }
  esp_camera_fb_return(fb);
  delay(100);

}
