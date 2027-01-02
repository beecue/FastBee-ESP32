// Generated offline by scripts/generate-voice-local.ps1 with Microsoft Huihui Desktop.
#pragma once
#include <cstdint>
namespace FastBee::VoiceSpeechData {
constexpr int16_t steps[] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
constexpr int8_t adjust[] = {-1,-1,-1,-1,2,4,6,8};
enum class Word : uint8_t {
    Zero,
    One,
    Two,
    Three,
    Four,
    Five,
    Six,
    Seven,
    Eight,
    Nine,
    Ten,
    Hundred,
    Thousand,
    Myriad,
    Negative,
    Point,
    Percent,
    Celsius,
    Fahrenheit,
    Degree,
    Volt,
    MilliVolt,
    Amp,
    MilliAmp,
    Watt,
    Kilowatt,
    Energy,
    Hertz,
    Pressure,
    Kpa,
    Lux,
    Speed,
    Rpm,
    Meter,
    Cm,
    Mm,
    Ppm,
    Millisecond,
    Hour,
    Minute,
    Second,
    Memory,
    Kb,
    Uptime,
    Volume,
    Brightness,
    Connected,
    Disconnected,
    Signal,
    Dbm,
    NoSignal,
    MqttOnline,
    MqttOffline,
    MqttUnknown,
    Reading,
    NoReading,
    UnknownUnit,
    Active,
    Inactive,
    Temperature,
    Qujing,
    Clear,
    MostlyClear,
    Cloudy,
    Overcast,
    Fog,
    Drizzle,
    Icy,
    Rain,
    Moderate,
    Heavy,
    Snow,
    Shower,
    SnowShower,
    Thunder,
    WeatherUnavailable,
    Stale,
    Forward,
    Reverse,
    Stop,
    CheckMotor,
    SwitchRequest,
    MotorPending,
    MotorAck,
    MotionUnknown,
    MotorUnconfirmed,
    Reference,
    Draft,
    Failed,
    Confirm,
    Cancelled,
    Expired,
    Fallback,
    Details,
    Network,
    Unavailable,
    LowMemory,
};
struct Clip { uint16_t samples; const char* data; };
constexpr Clip clips[] = {
#include "VoiceSpeechData01.h"
#include "VoiceSpeechData02.h"
#include "VoiceSpeechData03.h"
#include "VoiceSpeechData04.h"
#include "VoiceSpeechData05.h"
#include "VoiceSpeechData06.h"
#include "VoiceSpeechData07.h"
#include "VoiceSpeechData08.h"
#include "VoiceSpeechData09.h"
#include "VoiceSpeechData10.h"
#include "VoiceSpeechData11.h"
#include "VoiceSpeechData12.h"
#include "VoiceSpeechData13.h"
#include "VoiceSpeechData14.h"
#include "VoiceSpeechData15.h"
#include "VoiceSpeechData16.h"
#include "VoiceSpeechData17.h"
};
} // namespace FastBee::VoiceSpeechData
