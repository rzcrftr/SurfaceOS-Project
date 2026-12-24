#include "ssh_protocol.h"
#include <string.h>
static uint16_t le16(const uint8_t *p){return (uint16_t)(p[0]|((uint16_t)p[1]<<8));}
static void put16(uint8_t *p,uint16_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}
uint16_t ssh_crc(const uint8_t *p,size_t n){
 uint16_t c=0xffff;unsigned i;while(n--){c^=(uint16_t)((uint16_t)*p++<<8);for(i=0;i<8;i++)c=(uint16_t)((c<<1)^((c&0x8000)?0x1021:0));}return c;
}
static int valid(uint8_t type,size_t n){
 if(type==SSH_ACK||type==SSH_NAK)return n==0;
 if(type==SSH_DATA_SEQ||type==SSH_DATA_NSQ)return n>=8&&n<=SSH_MAX_PAYLOAD;
 return 0;
}
void ssh_parser_init(ssh_parser *p,uint32_t timeout,ssh_frame_cb cb,void *ctx){
 memset(p,0,sizeof(*p));p->timeout_ms=timeout;p->on_frame=cb;p->context=ctx;
}
static void discard(ssh_parser *p,size_t n){p->discarded+=n;p->used-=n;memmove(p->bytes,p->bytes+n,p->used);}
void ssh_parser_expire(ssh_parser *p,uint64_t now){
 /* A backwards clock also invalidates the partial frame, avoiding underflow. */
 if(p->used&&(now<p->last_byte_ms||now-p->last_byte_ms>p->timeout_ms)){p->expired++;discard(p,p->used);}
}
static void parse(ssh_parser *p){
 size_t n,total;uint8_t type;
 for(;;){
  if(p->used<2)return;
  if(p->bytes[0]!=0xaa||p->bytes[1]!=0x55){discard(p,1);continue;}
  if(p->used<8)return;
  if(ssh_crc(p->bytes+2,4)!=le16(p->bytes+6)){p->bad_header_crc++;discard(p,1);continue;}
  n=le16(p->bytes+3);type=p->bytes[2];
  if(n>SSH_MAX_PAYLOAD){p->bad_length++;discard(p,1);continue;}
  if(!valid(type,n)||(type==SSH_NAK&&p->bytes[5]!=0)){p->bad_type++;discard(p,1);continue;}
  total=n+10;if(p->used<total)return;
  if(ssh_crc(p->bytes+8,n)!=le16(p->bytes+8+n)){p->bad_payload_crc++;discard(p,1);continue;}
  p->frames++;
  /* Callback payload is borrowed until return; callback must not reenter feed. */
  if(p->on_frame)p->on_frame(p->context,type,p->bytes[5],p->bytes+8,n);
  p->used-=total;memmove(p->bytes,p->bytes+total,p->used);
 }
}
void ssh_parser_feed(ssh_parser *p,const uint8_t *b,size_t n,uint64_t now){
 size_t i;ssh_parser_expire(p,now);
 for(i=0;i<n;i++){
  /* Defense in depth: parse normally consumes/rejects before capacity. */
  if(p->used>=sizeof(p->bytes)){p->discarded+=p->used;p->used=0;}
  p->bytes[p->used++]=b[i];p->last_byte_ms=now;parse(p);
 }
}
size_t ssh_encode(uint8_t type,uint8_t seq,const uint8_t *payload,size_t n,uint8_t *out,size_t capacity){
 if(!valid(type,n)||(type==SSH_NAK&&seq!=0)||capacity<n+10||!out||(n&&!payload))return 0;
 out[0]=0xaa;out[1]=0x55;out[2]=type;put16(out+3,(uint16_t)n);out[5]=seq;
 put16(out+6,ssh_crc(out+2,4));if(n)memcpy(out+8,payload,n);
 put16(out+8+n,ssh_crc(payload,n));return n+10;
}
int ssh_decode_command(const uint8_t *b,size_t n,ssh_command *c){
 if(!b||!c||n<8||n>SSH_MAX_PAYLOAD||b[0]!=0x80)return 0;
 c->category=b[1];c->target=b[2];c->source=b[3];c->instance=b[4];c->request=le16(b+5);c->command=b[7];c->data=b+8;c->data_length=n-8;return 1;
}
size_t ssh_version_query(uint8_t seq,uint16_t request,uint8_t *b,size_t capacity){
 uint8_t payload[8]={0x80,0x01,0x01,0x00,0x00,0,0,0x13};
 if(request<0x100) { return 0; }
 put16(payload+5,request);
 return ssh_encode(SSH_DATA_SEQ,seq,payload,8,b,capacity);
}
int ssh_matches_version_response(const ssh_command *c,uint16_t request){
 return request>=0x100&&c&&c->category==1&&c->command==0x13&&c->instance==0&&c->target==0&&c->source==1&&c->request==request&&c->data_length==4;
}
