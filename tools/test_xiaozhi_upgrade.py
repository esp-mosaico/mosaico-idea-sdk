#!/usr/bin/env python3
"""Exercise protocol and media code with local fixtures and no network."""
from pathlib import Path
import json
import os
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from source_text import definition_in
from xiaozhi_perf import compare, metrics
from xiaozhi_web_search import web_search

ROOT = Path(__file__).resolve().parents[1]
X = ROOT / "vendor/espressif__esp_xiaozhi/src"
M = ROOT / "vendor/espressif__mcp-c-sdk/src"
B = ROOT / "components/mosaico_board"
CJSON = ROOT / "managed_components/espressif__cjson/cJSON"


def extract(path, *names):
    source = path.read_text()
    return "\n".join(definition_in(source, name) for name in names) + "\n"


PRELUDE = r'''
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_xiaozhi_udp_probe.h"
#include "board_notify_ogg.h"
#include "mosaico_voice_resample.h"
typedef int esp_err_t;
enum { ESP_FAIL=-1, ESP_ERR_INVALID_STATE=-2, ESP_ERR_NOT_FINISHED=-3 };
typedef unsigned TickType_t;
enum {UDP_SEND_BACKPRESSURE_DELAY_MS=10, pdTRUE=1};
#define pdMS_TO_TICKS(v) (v)
typedef struct {
    bool active;
    int socket;
    int mutex, aes;
    uint32_t generation, local_sequence;
    uint8_t nonce[16];
} udp_t, *esp_xiaozhi_udp_handle_t;
static udp_t sender={.active=true};
static int transfers, failures, locked, unavailable, interrupted;
static int64_t now;
static int64_t esp_timer_get_time(void) {return now;}
static void vTaskDelay(TickType_t ticks) {
    assert(!locked);now+=1000*ticks;
    if(interrupted) sender.generation++;
}
static int xSemaphoreTake(int mutex, TickType_t ticks) {
    (void)mutex;assert(!locked&&ticks<=10);return locked=!unavailable;
}
static void xSemaphoreGive(int mutex) {(void)mutex;assert(locked);locked=0;}
static int esp_xiaozhi_chat_aes_ctr_crypt(int *aes,size_t length,uint8_t *nonce,const uint8_t *in,uint8_t *out) {
    (void)aes;(void)nonce;memcpy(out,in,length);return 0;
}
static int fake_send(int socket,const uint8_t *bytes,size_t length,int flags) {
    (void)socket;assert(locked&&bytes[0]==1&&flags==MSG_DONTWAIT);transfers++;
    if(failures<0) return 1;
    if(failures>0){failures--;errno=EAGAIN;return -1;}
    return (int)length;
}
#define send fake_send
enum { CAMERA_IDLE, CAMERA_QUEUED, CAMERA_WAITING, CAMERA_CONFIRMED };
static bool consume_release;
static atomic_int confirmation;
static atomic_uint confirm_by_ms;
static bool prompt_visible, custom_ui;
static unsigned card_refreshes;
static struct {bool built, card_visible, turn_dismissed, camera_waiting, voice_detail_dirty;} s_voice;
static bool runtime_product_owns_voice_ui(void) {return custom_ui;}
static bool cancel_during_draw;
static void mosaico_rt_toast(const char *text) {(void)text;}
static void chrome_voice_refresh(void) {
    card_refreshes++;
    if (cancel_during_draw) atomic_store(&confirmation, CAMERA_IDLE);
}
#define CONFIG_MOSAICO_CAMERA_MCP 1
void board_camera_cancel_pending(void);

#define MAX_SECONDS 180
typedef struct {
    unsigned generation;
    char json[6145],url[768];
    struct {unsigned ms;char text[160];} lines[24];
    unsigned line,count,written,stream;
    int64_t deadline;
} notification_t;
static atomic_uint epoch,stream_generation,stream_handle;
static atomic_bool stopping;
typedef struct {bool valid;unsigned queued_samples,state,preemptions;} mosaico_board_product_audio_stream_snapshot_t;
enum {MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED=4};
static mosaico_board_product_audio_stream_snapshot_t played={.valid=true};
static char caption[160];
static void publish(bool notification,const char *text,unsigned generation) {
    assert(notification&&generation==epoch);
    strcpy(caption,text);
}
static bool mosaico_board_product_audio_stream_snapshot(unsigned stream,mosaico_board_product_audio_stream_snapshot_t *out) {
    assert(stream==1);
    *out=played;
    return true;
}
enum { ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_RESPONSE, ESP_ERR_NOT_SUPPORTED };
typedef struct { const char *url; } esp_mcp_request_context_t;
#define ESP_LOGI(...) ((void)0)
static esp_err_t esp_xiaozhi_chat_get_tool_vision(const esp_mcp_request_context_t *request,
    char *url,size_t capacity,char *token,size_t token_size) {
    (void)token;(void)token_size;
    if(!request)return ESP_ERR_INVALID_STATE;
    if(strlen(request->url)>=capacity)return ESP_ERR_INVALID_SIZE;
    strcpy(url,request->url);return ESP_OK;
}
#define ESP_RETURN_ON_FALSE(b,r,...) do { if (!(b)) return r; } while(0)
#define CONFIG_XIAOZHI_UDP_MAX_AUDIO_PAYLOAD_SIZE 1400
#define CONFIG_MCP_RECENT_REQUEST_IDS_MAX 64
#define esp_mcp_req_id_lock(m) ((void)(m))
#define esp_mcp_req_id_unlock(m) ((void)(m))
#define heap_caps_calloc(a,b,...) calloc(a,b)
#define portENTER_CRITICAL(m)
#define portEXIT_CRITICAL(m)
typedef struct {bool used; char session_id[32]; char request_id[64];} record_t;
typedef struct {record_t *recent_request_ids; size_t recent_request_id_cursor;} esp_mcp_t;
typedef struct {
    bool started,chat_connected,audio_channel_opened;
    char session_id[32],connection_id[32];
    uint32_t dialogue_generation;
} esp_xiaozhi_chat_t;
'''

MAIN = r'''
static bool decoded(void *ctx,const uint8_t *p,size_t len,unsigned ms) {
    assert(len==3 && ms==20 && p[0]==0xf8); ++*(unsigned*)ctx; return true;
}
static void page_crc(uint8_t *p,size_t size) {
    uint32_t crc=board_ogg_crc(p,size);
    for(int i=0;i<4;i++)p[22+i]=(crc>>(8*i))&255;
}
int main(void) {
    uint8_t frame[256]={0}, data[]={1,2,3,4};
    for(int v=1;v<=3;v++){
        size_t size,bytes;unsigned type;uint32_t ts;const uint8_t *decoded;
        assert(!esp_xiaozhi_protocol_encode_audio(v,data,4,0x12345678,frame,sizeof frame,&size));
        assert(!esp_xiaozhi_protocol_decode_frame(v,frame,size,&decoded,&bytes,&ts,&type));
        assert(bytes==4 && type==0 && ts==(v==2?0x12345678:0) && !memcmp(decoded,data,4));
        if(v!=1) assert(esp_xiaozhi_protocol_decode_frame(v,frame,size-1,&decoded,&bytes,&ts,&type));
        assert(esp_xiaozhi_protocol_encode_audio(v,data,4,0,frame,3,&size));
    }
    unavailable=1;
    assert(esp_xiaozhi_udp_send(&sender,data,4,0)==ESP_ERR_NOT_FINISHED&&!transfers);
    unavailable=0;failures=2;
    assert(!esp_xiaozhi_udp_send(&sender,data,4,0)&&transfers==3&&sender.local_sequence==1);
    transfers=0;failures=4;now=0;
    assert(esp_xiaozhi_udp_send(&sender,data,4,0)==ESP_ERR_NOT_FINISHED&&transfers==3&&now<=48000);
    transfers=0;failures=-1;
    assert(esp_xiaozhi_udp_send(&sender,data,4,0)==ESP_FAIL&&transfers==1);
    transfers=0;failures=2;interrupted=1;
    assert(esp_xiaozhi_udp_send(&sender,data,4,0)==ESP_ERR_INVALID_STATE&&transfers==1&&!locked);
    assert(!board_camera_action_key(true));
    const uint8_t ask = 1;
    confirmation = CAMERA_QUEUED;
    board_camera_cancel_pending();
    assert(!prompt(&ask, sizeof ask, NULL, 0));
    assert(confirmation == CAMERA_IDLE && !board_camera_action_key(true));
    s_voice.built = s_voice.card_visible = true;
    cancel_during_draw = true;
    confirmation = CAMERA_QUEUED;
    assert(!prompt(&ask, sizeof ask, NULL, 0));
    board_camera_pump();
    assert(!prompt_visible && confirmation == CAMERA_IDLE && !board_camera_action_key(true));
    cancel_during_draw = false;
    s_voice.built = s_voice.card_visible = false;
    card_refreshes = 0;
    confirmation=CAMERA_WAITING;
    confirm_by_ms=(uint32_t)(now/1000);
    assert(!board_camera_action_key(true)&&confirmation==CAMERA_WAITING);
    now=((int64_t)UINT32_MAX-2000)*1000;
    confirm_by_ms=(uint32_t)(now/1000)+5000;
    now+=4999000;
    assert(board_camera_action_key(true)&&confirmation==CAMERA_CONFIRMED);
    confirmation=CAMERA_IDLE;
    assert(board_camera_action_key(false)&&!board_camera_action_key(true));
    confirmation=CAMERA_WAITING;
    assert(!mosaico_rt_voice_camera_wait(true));
    s_voice.built=s_voice.card_visible=true;
    custom_ui=true;
    assert(!mosaico_rt_voice_camera_wait(true));
    custom_ui=false;
    prompt_visible=mosaico_rt_voice_camera_wait(true);
    board_camera_pump();
    assert(prompt_visible && s_voice.camera_waiting && s_voice.voice_detail_dirty && card_refreshes==1);
    board_voice_media_cancel();
    board_camera_pump();
    board_camera_pump();
    assert(confirmation==CAMERA_IDLE && !prompt_visible && !s_voice.camera_waiting && card_refreshes==2);
    assert(!board_camera_action_key(true));
    s_voice.turn_dismissed=true;
    assert(!mosaico_rt_voice_camera_wait(true));
    confirmation=CAMERA_CONFIRMED;
    board_camera_cancel_pending();
    assert(confirmation==CAMERA_CONFIRMED);
    confirmation=CAMERA_IDLE;
    epoch=0;
    esp_xiaozhi_udp_probe_t probe;
    esp_xiaozhi_udp_probe_init(&probe,data);
    for(int i=0;i<=50;i++){
        int action=esp_xiaozhi_udp_probe_poll(&probe,i*100000);
        assert(action==(i==0||i==10||i==30?ESP_XIAOZHI_PROBE_SEND:
                        i==50?ESP_XIAOZHI_PROBE_FAILED:ESP_XIAOZHI_PROBE_NONE));
    }
    esp_xiaozhi_udp_probe_init(&probe,data);
    esp_xiaozhi_udp_probe_poll(&probe,100);
    memcpy(frame,probe.packet,32);frame[0]=3;
    assert(esp_xiaozhi_udp_probe_matches(&probe,frame,32,101));
    assert(!esp_xiaozhi_udp_probe_matches(&probe,frame,31,101));
    assert(!esp_xiaozhi_udp_probe_matches(&probe,frame,32,5000100));
    frame[15]^=1;
    assert(!esp_xiaozhi_udp_probe_matches(&probe,frame,32,102));
    esp_xiaozhi_udp_probe_complete(&probe,102,0);
    assert(esp_xiaozhi_udp_probe_poll(&probe,15000101)==ESP_XIAOZHI_PROBE_NONE);
    uint8_t nonce[16]={0},packet[17]={1,0,0,1};
    packet[15]=2;
    assert(udp_accept_audio(packet,17,nonce,1));
    assert(!udp_accept_audio(packet,17,nonce,2));
    assert(!udp_accept_audio(packet,16,nonce,1));
    packet[3]=2;
    assert(!udp_accept_audio(packet,17,nonce,1));
    packet[3]=1;packet[5]=3;
    assert(!udp_accept_audio(packet,17,nonce,1));
    esp_xiaozhi_chat_t chat={true,true,true,"now","conn",9};
    cJSON *root=cJSON_Parse("{\"session_id\":\"now\"}");
    assert(message_generation(&chat,root)==9);
    assert(esp_xiaozhi_chat_connection_matches(&chat,"conn",9));
    assert(!esp_xiaozhi_chat_connection_matches(&chat,"conn",8));
    assert(!esp_xiaozhi_chat_connection_matches(&chat,"old",0));
    strcpy(chat.session_id,"later");
    assert(!message_generation(&chat,root));
    chat.audio_channel_opened=false;
    assert(!esp_xiaozhi_chat_connection_matches(&chat,"conn",9));
    assert(esp_xiaozhi_chat_connection_matches(&chat,"conn",0));
    cJSON_Delete(root);
    esp_mcp_t engine={0};char number[64],string[64];
    cJSON *id=cJSON_Parse("9007199254740991");
    assert(!esp_mcp_request_id_to_str(id,number,sizeof number));cJSON_Delete(id);
    id=cJSON_Parse("\"9007199254740991\"");
    assert(!esp_mcp_request_id_to_str(id,string,sizeof string));cJSON_Delete(id);
    assert(strcmp(number,string)&&!strcmp(number,"9007199254740991"));
    assert(!esp_mcp_is_duplicate_request_id(&engine,"conn",number));
    assert(esp_mcp_remember_request_id(&engine,"conn",number));
    assert(esp_mcp_is_duplicate_request_id(&engine,"conn",number));
    assert(!esp_mcp_is_duplicate_request_id(&engine,"conn",string));
    assert(!esp_mcp_is_duplicate_request_id(&engine,"other",number));
    esp_mcp_forget_request_ids_for_session(&engine,"conn");
    assert(!esp_mcp_is_duplicate_request_id(&engine,"conn",number));
    free(engine.recent_request_ids);
    int16_t pcm[1440];voice_resample_t resampler={0};
    for(int i=0;i<1440;i++)pcm[i]=1000;
    assert(voice_resample_24_to_16(&resampler,pcm,1440)==960);
    for(int i=20;i<960;i++)assert(pcm[i]==1000);
    for(int i=0;i<1440;i++)pcm[i]=i%2?10000:-10000;
    assert(voice_resample_24_to_16(&resampler,pcm,1440)==960);
    for(int i=20;i<960;i++)assert(abs(pcm[i])<100);
    unsigned calls=0;
    board_ogg_state_t state={0};
    uint8_t page[68]={0};
    memcpy(page,"OggS",4);page[5]=6;page[26]=3;page[27]=19;page[28]=16;page[29]=3;
    memcpy(page+30,"OpusHead",8);page[38]=1;page[39]=1;memcpy(page+49,"OpusTags",8);
    page[65]=0xf8;page[66]=0xff;page[67]=0xfe;page_crc(page,sizeof page);
    assert(board_ogg_page(&state,page,sizeof page,decoded,&calls)&&calls==1&&state.eos);
    assert(!board_ogg_page(&state,page,sizeof page,decoded,&calls));
    state=(board_ogg_state_t){0};page[39]=2;
    assert(!board_ogg_page(&state,page,sizeof page,decoded,&calls));
    page_crc(page,sizeof page);
    assert(!board_ogg_page(&state,page,sizeof page,decoded,&calls));
    char endpoint[96];
    esp_mcp_request_context_t call={"http://example.com/vision?k=one"};
    assert(!vision_endpoint(&call,endpoint,sizeof endpoint,NULL,0));
    assert(!strcmp(endpoint,"https://example.com/vision?k=one"));
    assert(vision_endpoint(&call,endpoint,strlen(call.url)+1,NULL,0)==ESP_ERR_INVALID_SIZE);
    assert(vision_endpoint(NULL,endpoint,sizeof endpoint,NULL,0)==ESP_ERR_INVALID_STATE);
    call.url="https://example.com/vision";
    assert(!vision_endpoint(&call,endpoint,sizeof endpoint,NULL,0)&&!strcmp(endpoint,call.url));
    call.url="http://e:8080/v";
    assert(vision_endpoint(&call,endpoint,sizeof endpoint,NULL,0)==ESP_ERR_NOT_SUPPORTED);
    call.url="http://bad@host/v";
    assert(vision_endpoint(&call,endpoint,sizeof endpoint,NULL,0)==ESP_ERR_NOT_SUPPORTED);
    assert(trusted_url("https://cdn.xiaozhi.me/notify.ogg"));
    assert(!trusted_url("http://xiaozhi.me/audio") && !trusted_url("https://evilxiaozhi.me/a"));
    assert(!trusted_url("https://evil@xiaozhi.me/a") && !trusted_url("https://xiaozhi.me.example/a"));
    notification_t n={.stream=1,.written=3200,.deadline=now+1000000};
    strcpy(n.json,"{\"audio_url\":\"https://cdn.xiaozhi.me/a\",\"subtitles\":["
                  "{\"start_ms\":150,\"text\":\"second\"},{\"start_ms\":0,\"text\":\"first\"},"
                  "{\"start_ms\":-2,\"text\":\"bad\"}]}");
    assert(parse(&n)&&n.count==2);
    played.queued_samples=n.written;
    bool drained=true;
    assert(position(&n,&drained)&&!caption[0]&&!drained);
    played.queued_samples=1600;
    assert(position(&n,&drained)&&!strcmp(caption,"first")&&!drained);
    played.queued_samples=0;
    assert(position(&n,&drained)&&!strcmp(caption,"second")&&drained);
    played.preemptions=1;
    assert(!position(&n,NULL));
    played.preemptions=0;
    stream_handle=1;
    assert(!board_voice_media_interrupted(1));
    board_voice_media_cancel();
    assert(!position(&n,NULL)&&board_voice_media_interrupted(1)&&!board_voice_media_interrupted(2));
    strcpy(n.json,"{\"audio_url\":\"https://untrusted.example/a\"}");
    assert(!parse(&n));
    char output[4096];
    assert(format_search("{\"results\":[{\"title\":\"Test\",\"content\":\"Data\"}]}",output));
    assert(strstr(output,"Data"));
    assert(format_firecrawl("{\"data\":{\"web\":[{\"description\":\"Snippet\"}]}}",output));
    assert(strstr(output,"Snippet") && !format_firecrawl("{}",output));
    const uint8_t crc_sample[]={'1','2','3','4','5','6','7','8','9',0x37,0x4b};
    assert(valid_block(crc_sample,9) && !valid_block(crc_sample,8));
    return 0;
}
'''


HTTP_STUBS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
typedef int esp_err_t;
enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_INVALID_ARG=-2, ESP_ERR_NO_MEM=-3,
       ESP_ERR_INVALID_SIZE=-4, ESP_ERR_INVALID_STATE=-5, ESP_ERR_INVALID_RESPONSE=-6, ESP_ERR_TIMEOUT=-7 };
#define ESP_RETURN_ON_FALSE(expr,err,tag,...) do { (void)(tag); if (!(expr)) return err; } while (0)
#define ESP_RETURN_ON_ERROR(ret,tag,...) do { (void)(tag); if ((ret)!=ESP_OK) return ret; } while (0)
#define ESP_XIAOZHI_VISION_EXPLAIN_TOKEN_LEN 512
#define MAX_BODY 16384
#define KEY_CAP 192
#define URL "https://example.com/search"
enum { HTTP_METHOD_POST=1, esp_crt_bundle_attach=1 };
typedef struct {char explain_url[512], explain_token[512];} esp_xiaozhi_vision_t;
typedef struct {char mac_address[20],uuid[48];} esp_xiaozhi_chat_board_info_t;
typedef struct {
    const char *url;
    int method,timeout_ms,buffer_size,buffer_size_tx,crt_bundle_attach;
    bool disable_auto_redirect;
} esp_http_client_config_t;
typedef struct {
    int status, expected, sent, reads;
    bool chunked,complete,closed,auth;
    unsigned char upload[9000];
    int read_pos, reply_len;
} fixture;
typedef fixture *esp_http_client_handle_t;
static fixture f;
static int64_t now;
static int64_t esp_timer_get_time(void) {return now;}
static bool load_key(char *out) {strcpy(out,"fixture");return true;}
static int esp_xiaozhi_chat_get_board_info(esp_xiaozhi_chat_board_info_t *b) {
    strcpy(b->mac_address,"device");
    strcpy(b->uuid,"client");
    return ESP_OK;
}
static fixture *esp_http_client_init(const esp_http_client_config_t *cfg) {
    assert(cfg->disable_auto_redirect && cfg->method==HTTP_METHOD_POST && cfg->crt_bundle_attach);
    assert(!strncmp(cfg->url,"https://",8));
    return &f;
}
static int esp_http_client_set_timeout_ms(fixture *h,int ms) {
    assert(h==&f && ms>0 && ms<=10000);
    return ESP_OK;
}
static int esp_http_client_set_header(fixture *h,const char *k,const char *v) {
    if(!strcmp(k,"Authorization"))h->auth=!strcmp(v,"Bearer fixture");
    return ESP_OK;
}
static int esp_http_client_open(fixture *h,int length) {
    assert(length>0 && h->auth);
    h->expected=length;
    return ESP_OK;
}
static int esp_http_client_write(fixture *h,const char *p,int size) {
    assert(size>0 && size<=2048);
    int n=size>127?127:size;
    assert(h->sent+n<=(int)sizeof h->upload);
    memcpy(h->upload+h->sent,p,n);
    h->sent+=n;
    return n;
}
static int64_t esp_http_client_fetch_headers(fixture *h) {
    assert(h->sent==h->expected);
    return h->chunked?0:h->reply_len;
}
static int esp_http_client_get_status_code(fixture *h) {return h->status;}
static bool esp_http_client_is_complete_data_received(fixture *h) {return h->complete;}
static int esp_http_client_read(fixture *h,char *out,int size) {
    assert(size>0);
    int n=h->reply_len-h->read_pos;
    if(n>size)n=size;
    if(n>511)n=511;
    h->reads++;
    memset(out,'x',n);
    h->read_pos+=n;
    return n;
}
static void esp_http_client_cleanup(fixture *h) {h->closed=true;}
'''

HTTP_MAIN = r'''
int main(void) {
    const esp_xiaozhi_vision_t cfg={"https://example.com/vision","fixture"};
    uint8_t jpeg[5000];
    memset(jpeg,0xab,sizeof jpeg);
    char reply[64], search[MAX_BODY+1];
    size_t used=0;
    /* IDF may parse the complete body before the caller drains the read cache. */
    for(int chunked=0;chunked<2;chunked++) {
        f=(fixture){.status=200,.reply_len=32,.complete=true,.chunked=chunked};
        assert(esp_xiaozhi_vision_explain_jpeg(&cfg,"test","img.jpg","identify",jpeg,
                   sizeof jpeg,reply,sizeof reply,&used)==ESP_OK);
        assert(f.closed && used==32 && strlen(reply)==32 && f.reads>0);
        char *start=strstr((char *)f.upload,"image/jpeg\r\n\r\n");
        assert(start);
        start+=strlen("image/jpeg\r\n\r\n");
        assert(!memcmp(start,jpeg,sizeof jpeg));
        assert(!strcmp(start+sizeof jpeg,"\r\n--" ESP_XIAOZHI_VISION_BOUNDARY "--\r\n"));
        f=(fixture){.status=200,.reply_len=64,.complete=true,.chunked=chunked};
        assert(esp_xiaozhi_vision_explain_jpeg(&cfg,"test","img.jpg","identify",jpeg,
                   sizeof jpeg,reply,sizeof reply,&used)==ESP_ERR_INVALID_RESPONSE);
        assert(!used && !reply[0] && f.closed);
        f=(fixture){.status=200,.reply_len=MAX_BODY,.complete=true,.chunked=chunked};
        assert(post("{}",search) && f.closed && strlen(search)==MAX_BODY);
        f=(fixture){.status=200,.reply_len=MAX_BODY+1,.complete=true,.chunked=chunked};
        assert(!post("{}",search) && f.closed);
        f=(fixture){.status=200,.reply_len=12,.complete=false,.chunked=chunked};
        assert(!post("{}",search) && f.closed);
        f=(fixture){.status=302,.reply_len=12,.complete=true,.chunked=chunked};
        assert(!post("{}",search) && f.closed && !f.reads);
    }
    return 0;
}
'''


class UpgradeTests(unittest.TestCase):
    def test_camera_failure_recovery(self):
        code = (ROOT / "sim/mcp_wire/camera.c").read_text()
        code += extract(B / "src/board_camera_mcp.c", "valid_format", "sensor_control",
                        "set_sc_register", "configure_sensor", "capture")
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "camera.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", str(source), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


    def test_http_upload_and_buffered_replies(self):
        vision = X / "esp_xiaozhi_vision.c"
        boundary = next(line for line in vision.read_text().splitlines()
                        if line.startswith("#define ESP_XIAOZHI_VISION_BOUNDARY "))
        code = HTTP_STUBS + boundary + "\n"
        code += extract(vision, "write_part", "esp_xiaozhi_vision_explain_jpeg")
        code += extract(B / "src/board_search_mcp.c", "clear_key", "remaining", "post")
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "http.c"
            source.write_text(code + HTTP_MAIN)
            exe = Path(folder) / "http"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", str(source), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_protocol_media_and_search(self):
        code = PRELUDE
        code += extract(X/"esp_xiaozhi_protocol.c", "frame_read_u32", "frame_write_u32",
                        "esp_xiaozhi_protocol_encode_audio", "esp_xiaozhi_protocol_decode_frame")
        code += extract(X/"esp_xiaozhi_udp.c", "udp_accept_audio", "esp_xiaozhi_udp_send")
        code += extract(X/"esp_xiaozhi_chat.c", "message_generation", "esp_xiaozhi_chat_connection_matches")
        code += extract(M/"esp_mcp_engine.c", "esp_mcp_request_id_to_str", "esp_mcp_remember_request_id",
                        "esp_mcp_is_duplicate_request_id", "esp_mcp_forget_request_ids_for_session")
        code += '#define CONFIG_MOSAICO_NOTIFY_DOMAIN "xiaozhi.me"\n'
        code += extract(B/"src/board_voice_media.c", "trusted_url", "parse", "current", "position",
                        "board_voice_media_cancel", "board_voice_media_interrupted")
        code += extract(ROOT/"components/mosaico_core/src/mosaico_runtime_voice.c",
                        "mosaico_rt_voice_camera_wait")
        code += extract(B/"src/board_camera_mcp.c", "valid_block", "board_camera_action_key",
                        "board_camera_cancel_pending", "board_camera_pump", "prompt", "vision_endpoint")
        search = B/"src/board_search_mcp.c"
        code += "#define CONFIG_MOSAICO_SEARCH_TAVILY 1\n" + extract(search, "append_field", "format_search")
        code += "#undef CONFIG_MOSAICO_SEARCH_TAVILY\n"
        code += extract(search, "format_search").replace("format_search", "format_firecrawl")
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder)/"upgrade.c"
            source.write_text(code + MAIN)
            exe = Path(folder)/"upgrade"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(CJSON),
                            "-I", str(X/"priv_include"), "-I", str(B/"private"),
                            "-I", str(ROOT/"components/mosaico_voice/private"),
                            str(source), str(CJSON/"cJSON.c"), "-o", str(exe), "-lm"], check=True)
            subprocess.run([str(exe)], check=True)

    @patch("http.client.HTTPSConnection")
    def test_bridge(self, client):
        with patch.dict(os.environ, {"TAVILY_API_KEY": "test", "FIRECRAWL_API_KEY": "test"}):
            response = client.return_value.getresponse.return_value
            response.status = 200
            for provider in ("tavily", "firecrawl"):
                os.environ["MOSAICO_SEARCH_PROVIDER"] = provider
                rows = [{"title": "test", "url": "https://example.com/source", "description": "ok"}]
                response.read.return_value = json.dumps({"results": rows, "data": {"web": rows}}).encode()
                self.assertEqual(web_search("news")["sources"][0]["snippet"], "ok")
                response.read.return_value = b"x" * 16385
                with self.assertRaises(ValueError):
                    web_search("news")
                with self.assertRaises(ValueError):
                    web_search(" ")

    def test_gateway_summary_and_thresholds(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "gateway.ndjson"
            def row(n, text):
                return json.dumps({"boot_id": 11, "event_id": n, "text": text})
            sample = "wake_first_pcm_ms=850 min_internal=32768 largest_internal=24576"
            path.write_text("\n".join([row(1, sample), row(1, sample), row(2, sample),
                row(3, "realtime session ended reason=idle frames=9/10 dropped=1 guarded=3 barges=2"),
                row(4, "Photo result=ESP_OK total_ms=731"), row(5, "Registered MCP tool self.timer.start"),
                row(8, "UDP probe close_ms=5064 attempts=3 suppressed=3"), row(9, "UDP RTT: 43.123 ms"),
                row(10, "Device replay PASS pairs=100 applied=100 elapsed_ms=1028"),
                row(11, "Local camera test n=1 result=ESP_OK jpeg_valid=0 bytes=4 ms=80"),
                row(12, "Local camera test n=2 result=ESP_OK jpeg_valid=1 bytes=8192 ms=346"),
                row(13, "Synthetic vision result=ESP_OK total_ms=2399")]))
            candidate = metrics(path)
            self.assertEqual((candidate["count"], candidate["dropped_frames"], candidate["admitted_speech"]),
                             (2, 1, 2))
            self.assertEqual((candidate["photo_successes"], candidate["tools_observed"]), (1, 1))
            self.assertEqual([x["ok"] for x in candidate["local_camera_checks"]], [False, True])
            self.assertEqual(candidate["synthetic_vision_checks"], [{"ok": True, "ms": 2399}])
            self.assertEqual(candidate["replay_tests"][0]["applied"], 100)
            self.assertEqual(candidate["udp_loss_tests"][0]["close_ms"], 5064)
            self.assertEqual(candidate["udp_rtt_max_ms"], 43.123)
            baseline = {"p50_ms": 1000, "p95_ms": 1000}
            self.assertTrue(all(compare(baseline, candidate)["checks"].values()))
            with path.open("a") as output:
                output.write("\n" + row(6, "MEM heap at 65s: internal free=43000 min=30000 largest=21000"))
            checked = compare(baseline, metrics(path))["checks"]
            self.assertFalse(checked["minimum_internal"])
            self.assertFalse(checked["largest_block"])
            path.write_text(row(7, "not a latency sample"))
            self.assertIsNone(metrics(path, allow_empty=True)["p95_ms"])
            with self.assertRaises(ValueError):
                metrics(path)

    def test_performance_report(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/"serial.log"
            path.write_text("".join(f"wake_first_pcm_ms={i} min_internal=42000 largest_internal=27000\n"
                                    for i in range(1, 101)))
            self.assertEqual(metrics(path)["p50_ms"], 50)
            self.assertEqual(metrics(path)["p95_ms"], 95)


if __name__ == "__main__":
    unittest.main()
