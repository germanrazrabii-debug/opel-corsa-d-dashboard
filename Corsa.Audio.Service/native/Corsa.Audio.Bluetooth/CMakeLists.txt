cmake_minimum_required(VERSION 3.21)
project(CorsaAudioBluetooth LANGUAGES C)

add_executable(Corsa.Audio.Bluetooth main.c worker_frame.c)
set_target_properties(Corsa.Audio.Bluetooth PROPERTIES OUTPUT_NAME "Corsa.Audio.Bluetooth")

target_compile_features(Corsa.Audio.Bluetooth PRIVATE c_std_17)
