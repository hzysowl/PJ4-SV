// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

/// Wire structures and constants from ArduPilot's AP_Logger DataFlash format.
///
/// The field layouts are intentionally packed to match the firmware's binary
/// records. Keep them synchronized with ArduPilot's AP_Logger/LogStructure.h.

#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Packed-structure macro cross-platform.
#ifdef _MSC_VER
#define PJ_APBIN_PACKED_STRUCT(definition) __pragma(pack(push, 1)) definition __pragma(pack(pop))
#else
#define PJ_APBIN_PACKED_STRUCT(definition) definition __attribute__((packed))
#endif

/*
The contents of this file were mainly taken from the ArduPilot source code:
  - https://github.com/ArduPilot/ardupilot/

For more details please have a look at:
  - https://github.com/ArduPilot/ardupilot/tree/master/libraries/AP_Logger

If the ArduPilot source code for the logging mechanism is changed it may be necessary
to update the content of this file!
*/

/*
An ArduPilot logfile consists of messages.
The format message (FMT) is the base message which defines the content of any other message.
A message is structured as follows:

  Each message begins with a header
    - The header consists of the header identification sequence and the message id
      - identification sequence:  HEAD_BYTE1, HEAD_BYTE2
      - message id:               unique number of the message (uint8_t, therefore a maximum of 255 different message
types)
    - A message can contain up to 16 fields, in which the logging data is stored
    - Usually, the first field of a message is time
*/

/*
  The format message (FMT) has a hardcoded message id of 128
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 1446
*/
static constexpr uint8_t LOG_FORMAT_MSG = 128;

/*
  These are two bytes for the header identification sequence
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 119 - 120
*/
static constexpr uint8_t HEAD_BYTE1 = 0xA3;  // Decimal 163
static constexpr uint8_t HEAD_BYTE2 = 0x95;  // Decimal 149

/*
  Message header definition
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 113 - 115
*/
#define LOG_PACKET_HEADER uint8_t head1, head2, msgid;
// #define LOG_PACKET_HEADER_INIT(id) head1 : HEAD_BYTE1, head2 : HEAD_BYTE2, msgid : id
#define LOG_PACKET_HEADER_LEN 3  // bytes required for LOG_PACKET_HEADER

/*
  If you need to change this section, please also fix dataload_apbin.cpp (handle_message_received)!
  AP_Logger: Format Types (https://github.com/ArduPilot/ardupilot/tree/master/libraries/AP_Logger#format-types)
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 9 - 28
*/
/*
  Based on:
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 150 - 155
*/
static constexpr uint8_t MAX_NAME_SIZE = 5 - 1;          // message name, max 4 chars
static constexpr uint8_t MAX_FORMAT_SIZE = 17 - 1;       // max 16 fields per message
static constexpr uint8_t MAX_LABELS_SIZE = 65 - 1;       // max 16 fields per message, field names max 64 chars in total
static constexpr uint8_t MAX_UNITS_SIZE = 17 - 1;        // max 16 fields per message
static constexpr uint8_t MAX_MULTIPLIERS_SIZE = 17 - 1;  // max 16 fields per message

/*
  FMT - format
  - The FMT-message is the base message which defines the content of any other message
  - The FMT-message has a hardcoded message id of LOG_FORMAT_MSG (128)
  - message name and message id are defined here
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 160 - 167
*/
PJ_APBIN_PACKED_STRUCT(struct log_Format {
  LOG_PACKET_HEADER;
  uint8_t type;  // message id
  uint8_t length;
  char name[MAX_NAME_SIZE];      // message name           example: "PIDR"
  char format[MAX_FORMAT_SIZE];  // format                 example: "QfffffffffB"
  char labels[MAX_LABELS_SIZE];  // label (field names)    example: "TimeUS,Tar,Act,Err,P,I,D,FF,Dmod,SRate,Limit"
});

/*
  FMTU - format unit
  - The FMTU-message defines units and multipliers for the fields of a message
  - units and multipliers are encoded as characters
    - file: libraries/AP_Logger/LogStructure.h (commit: b80cc9a)
    - line: 183 - 188
*/
PJ_APBIN_PACKED_STRUCT(struct log_Format_Units {
  LOG_PACKET_HEADER;
  uint64_t time_us;
  uint8_t format_type;
  char units[MAX_UNITS_SIZE];              // units        example: "s----------"
  char multipliers[MAX_MULTIPLIERS_SIZE];  // multipliers  example: "F----------"
});

PJ_APBIN_PACKED_STRUCT(struct log_param {
  LOG_PACKET_HEADER;
  uint64_t time_us;
  char name[16];
  float value;
  float default_value;
});

/// Most recent parameter value carried by a PARM record.
struct Parameter {
  std::string name;
  double value;
  double default_value;
};

static_assert(sizeof(log_Format) == 89);
static_assert(sizeof(log_Format_Units) == 44);
static_assert(sizeof(log_param) == 35);
