#include "ssh_protocol.h"
#include <stdio.h>
#include <string.h>
static unsigned tests,failures,seen;static uint8_t seenType,seenSeq,seenPayload[SSH_MAX_PAYLOAD];static size_t seenLength;
static void expect(int ok,const char *name){tests++;if(!ok){failures++;printf("FAIL %s\n",name);}else printf("PASS %s\n",name);}
static void onframe(void *c,uint8_t t,uint8_t seq,const uint8_t *b,size_t n){(void)c;seen++;seenType=t;seenSeq=seq;seenLength=n;if(n)memcpy(seenPayload,b,n);}
static void reset(ssh_parser *p){seen=0;ssh_parser_init(p,100,onframe,0);}
int main(void){
 ssh_parser p;ssh_command c;uint8_t frame[SSH_FRAME_CAPACITY],bad[SSH_FRAME_CAPACITY],joined[2*SSH_FRAME_CAPACITY],ack[10],max[SSH_MAX_PAYLOAD];size_t n,i,split;uint32_t rng=0x12345678;
 expect(ssh_crc((const uint8_t *)"123456789",9)==0x29b1,"CRC CCITT-FALSE independent check vector");
 expect(ssh_crc(0,0)==0xffff,"Empty payload CRC");
 n=ssh_version_query(255,0x1234,frame,sizeof(frame));
 expect(n==18&&frame[5]==255&&frame[13]==0x34&&frame[14]==0x12,"Version request wire layout");
 if(n!=18)return 1;
 expect(!ssh_version_query(0,1,bad,sizeof(bad)),"Reserved request IDs excluded");
 expect(!ssh_encode(SSH_DATA_SEQ,1,max,7,bad,sizeof(bad)),"Short command frame rejected");
 expect(!ssh_encode(SSH_ACK,1,max,1,bad,sizeof(bad)),"ACK with payload rejected");
 expect(!ssh_encode(SSH_NAK,1,0,0,bad,sizeof(bad)),"NAK sequence must be zero");
 expect(!ssh_encode(SSH_DATA_SEQ,1,max,SSH_MAX_PAYLOAD,bad,10),"Output capacity checked");
 for(split=0;split<=n;split++){reset(&p);ssh_parser_feed(&p,frame,split,0);ssh_parser_feed(&p,frame+split,n-split,1);if(seen!=1||p.used)break;}
 expect(split==n+1,"Every possible two-part frame boundary");
 reset(&p);for(i=0;i<n;i++)ssh_parser_feed(&p,frame+i,1,i);expect(seen==1&&seenSeq==255&&seenType==SSH_DATA_SEQ,"Byte-wise fragmented input");
 expect(ssh_decode_command(seenPayload,seenLength,&c)&&c.request==0x1234&&c.target==1&&c.source==0,"Command decoding without unaligned casts");
 reset(&p);memcpy(joined,frame,n);memcpy(joined+n,frame,n);ssh_parser_feed(&p,joined,2*n,1);expect(seen==2,"Coalesced frame delivery");
 reset(&p);memcpy(bad,frame,n);bad[6]^=1;ssh_parser_feed(&p,bad,n,1);ssh_parser_feed(&p,frame,n,2);expect(seen==1&&p.bad_header_crc,"Header CRC rejection and resynchronization");
 reset(&p);memcpy(bad,frame,n);bad[n-1]^=1;ssh_parser_feed(&p,bad,n,1);ssh_parser_feed(&p,frame,n,2);expect(seen==1&&p.bad_payload_crc,"Payload CRC rejection and resynchronization");
 reset(&p);memcpy(bad,frame,n);bad[3]=0xff;bad[4]=0xff;{uint16_t crc=ssh_crc(bad+2,4);bad[6]=(uint8_t)crc;bad[7]=(uint8_t)(crc>>8);}ssh_parser_feed(&p,bad,n,1);ssh_parser_feed(&p,frame,n,2);expect(seen==1&&p.bad_length,"CRC-valid malicious length rejected");
 reset(&p);ssh_parser_feed(&p,frame,9,1);ssh_parser_expire(&p,102);ssh_parser_feed(&p,frame,n,103);expect(seen==1&&p.expired==1,"Partial frame timeout recovers");
 reset(&p);ssh_parser_feed(&p,frame,9,500);ssh_parser_expire(&p,2);expect(p.expired==1&&!p.used,"Backwards clock discards partial frame");
 reset(&p);bad[0]=0xaa;bad[1]=0xaa;ssh_parser_feed(&p,bad,2,1);ssh_parser_feed(&p,frame,n,2);expect(seen==1,"Overlapping synchronization markers");
 for(i=0;i<sizeof(max);i++) { max[i]=(uint8_t)i; }
 max[0]=0x80;n=ssh_encode(SSH_DATA_SEQ,0,max,sizeof(max),frame,sizeof(frame));reset(&p);ssh_parser_feed(&p,frame,n,0);expect(seen==1&&seenLength==sizeof(max)&&!memcmp(seenPayload,max,sizeof(max)),"Maximum bounded payload");
 n=ssh_encode(SSH_ACK,255,0,0,ack,sizeof(ack));reset(&p);ssh_parser_feed(&p,ack,n,0);expect(seen==1&&seenType==SSH_ACK&&seenSeq==255,"ACK frame and sequence wrap endpoint");
 n=ssh_encode(SSH_NAK,0,0,0,ack,sizeof(ack));reset(&p);ssh_parser_feed(&p,ack,n,0);expect(seen==1&&seenType==SSH_NAK,"NAK frame");
 {uint8_t response[12]={0x80,1,0,1,0,0x34,0x12,0x13,1,2,3,4};ssh_decode_command(response,sizeof(response),&c);expect(ssh_matches_version_response(&c,0x1234),"Response routes and request ID match");c.request++;expect(!ssh_matches_version_response(&c,0x1234),"Wrong response ID rejected");c.request--;c.target=1;expect(!ssh_matches_version_response(&c,0x1234),"Wrong direction rejected");}
 reset(&p);for(i=0;i<1000000;i++){uint8_t b;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;b=(uint8_t)rng;ssh_parser_feed(&p,&b,1,i/200);if(p.used>sizeof(p.bytes))break;}
 n=ssh_version_query(0,0x100,frame,sizeof(frame));ssh_parser_expire(&p,10000);ssh_parser_feed(&p,frame,n,10001);expect(i==1000000&&seen>=1&&p.used<sizeof(p.bytes),"Million-byte deterministic malformed stream stays bounded and recovers");
 printf("%u checks, %u failures\n",tests,failures);return failures?1:0;
}
