/* Original portable implementation of the documented Surface SSH wire format.
 * References and engineering limits are recorded in README.md.
 * No hardware IO, OS APIs, allocation, locking or transmission in this module.
 */
#ifndef SURFACE_SSH_PROTOCOL_H
#define SURFACE_SSH_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SSH_MAX_PAYLOAD 512u
#define SSH_FRAME_CAPACITY (SSH_MAX_PAYLOAD+10u)
#define SSH_ACK 0x40u
#define SSH_NAK 0x04u
#define SSH_DATA_SEQ 0x80u
#define SSH_DATA_NSQ 0x00u
typedef void (*ssh_frame_cb)(void *,uint8_t,uint8_t,const uint8_t *,size_t);
typedef struct {
 uint8_t bytes[SSH_FRAME_CAPACITY];size_t used;
 uint64_t last_byte_ms;uint32_t timeout_ms;
 uint64_t frames,bad_header_crc,bad_payload_crc,bad_length,bad_type,expired,discarded;
 ssh_frame_cb on_frame;void *context;
} ssh_parser;
typedef struct {
 uint8_t category,target,source,instance,command;uint16_t request;
 const uint8_t *data;size_t data_length;
} ssh_command;
uint16_t ssh_crc(const uint8_t *,size_t);
void ssh_parser_init(ssh_parser *,uint32_t,ssh_frame_cb,void *);
void ssh_parser_expire(ssh_parser *,uint64_t);
void ssh_parser_feed(ssh_parser *,const uint8_t *,size_t,uint64_t);
size_t ssh_encode(uint8_t,uint8_t,const uint8_t *,size_t,uint8_t *,size_t);
int ssh_decode_command(const uint8_t *,size_t,ssh_command *);
/* Offline version-query serialization only, no transport; requires request>=0x100. */
size_t ssh_version_query(uint8_t,uint16_t,uint8_t *,size_t);
int ssh_matches_version_response(const ssh_command *,uint16_t);
#ifdef __cplusplus
}
#endif
#endif
