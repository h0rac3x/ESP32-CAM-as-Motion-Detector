#pragma once

void connectivity_init(); // start the connectivity module

bool connectivity_is_alarm_armed(); // return true when alarm is armed

void connectivity_set_alarm_armed(bool armed); // set manualy the allarm with commands START/STOP

bool connectivity_is_cooldown_ready(); // return true when the cooldown time has passed since the last alarm

void connectivity_send_alert(); // it starts the cooldown and send to queue the Bot notification.

void connectivity_set_sensor_ok(bool ok);
bool connectivity_is_sensor_ok(); //used to check if sensor is working

void print_memory_info(); //print the free memory and the largest block available in the internal RAM