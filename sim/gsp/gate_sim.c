/* The seam gates' shared GSP-side harness (gate_sim.h). */
#include "gate_sim.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "gsp_sim_bridge.h"

enum { LINE = 1024 };

esp_gsp_handle_t gate_ui;
uint32_t gate_now;

static const gate_sim_t *s_gate;
static int s_api = -1;
static unsigned s_api_id;
static const char *s_out;
static FILE *s_frames;
static bool s_frames_first = true;

static bool write_all(int fd, const char *p, size_t n) {
  while (n) {
    const ssize_t w = write(fd, p, n);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) return false;
    p += w;
    n -= (size_t)w;
  }
  return true;
}

/* One JSON-RPC message with its Content-Length header. */
static char *read_message(void) {
  char head[256];
  size_t h = 0;
  while (h < sizeof head - 1) {
    if (read(s_api, head + h, 1) != 1) return NULL;
    h++;
    if (h >= 4 && !memcmp(head + h - 4, "\r\n\r\n", 4)) break;
  }
  head[h] = 0;
  const char *length = strstr(head, "Content-Length:");
  if (!length) return NULL;
  const size_t size = strtoul(length + 15, NULL, 10);
  char *body = malloc(size + 1);
  for (size_t got = 0; body && got < size;) {
    const ssize_t r = read(s_api, body + got, size - got);
    if (r <= 0) {
      free(body);
      return NULL;
    }
    got += (size_t)r;
  }
  if (body) body[size] = 0;
  return body;
}

bool gate_sim_call(const char *method, const char *params) {
  char body[PATH_MAX + 256], head[64];
  const unsigned id = ++s_api_id;
  const int n = snprintf(body, sizeof body,
                         "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"%s\",\"params\":%s}", id,
                         method, params);
  const int m = snprintf(head, sizeof head, "Content-Length: %d\r\n\r\n", n);
  if (n <= 0 || (size_t)n >= sizeof body || !write_all(s_api, head, (size_t)m) ||
      !write_all(s_api, body, (size_t)n))
    return false;
  char key[32];
  snprintf(key, sizeof key, "\"id\":%u", id);
  for (;;) {
    char *reply = read_message();
    if (!reply) return false;
    const bool mine = strstr(reply, key) != NULL;
    const bool failed = mine && strstr(reply, "\"error\"") != NULL;
    if (failed) fprintf(stderr, "%s: %s: %s\n", s_gate->name, method, reply);
    free(reply);
    if (mine) return !failed;
  }
}

static bool api_open(const char *path) {
  struct sockaddr_un address = {.sun_family = AF_UNIX};
  if (strlen(path) >= sizeof address.sun_path) return false;
  strcpy(address.sun_path, path);
  s_api = socket(AF_UNIX, SOCK_STREAM, 0);
  return s_api >= 0 && connect(s_api, (struct sockaddr *)&address, sizeof address) == 0;
}

bool gate_sim_poll(void) { return gsp_sim_bridge_poll(gate_ui, 0) == ESP_GSP_OK; }

bool gate_sim_settle(void) {
  if (!gate_sim_poll()) return false;
  const esp_gsp_err_t err = esp_gsp_flush(gate_ui, 5000);
  if (err != ESP_GSP_OK) fprintf(stderr, "%s: flush failed (%d)\n", s_gate->name, err);
  return err == ESP_GSP_OK;
}

bool gate_sim_wait(uint32_t frames) {
  if (!frames) return true;
  char params[64];
  snprintf(params, sizeof params, "{\"frames\":%u}", (unsigned)frames);
  return gate_sim_call("wait", params);
}

bool gate_sim_screenshot(const char *file) {
  char path[PATH_MAX], params[PATH_MAX + 64];
  const int n = snprintf(path, sizeof path, "%s/%s", s_out, file);
  if (n < 0 || (size_t)n >= sizeof path) return false;
  if (path[0] != '/') {
    fprintf(stderr, "%s: the output directory must be absolute\n", s_gate->name);
    return false;
  }
  snprintf(params, sizeof params, "{\"path\":\"%s\",\"format\":\"raw\"}", path);
  return gate_sim_call("screenshot", params);
}

bool gate_sim_capture(const char *name) {
  if (!gate_sim_settle()) return false;
  char file[PATH_MAX];
  const int n = snprintf(file, sizeof file, "%s.rgb565", name);
  if (n < 0 || (size_t)n >= sizeof file) return false;
  if (!gate_sim_screenshot(file)) return false;
  fprintf(s_frames, "%s\n {\"name\": \"%s\", \"t_ms\": %u}", s_frames_first ? "" : ",", name,
          (unsigned)gate_now);
  s_frames_first = false;
  return true;
}

bool gate_sim_feed(int x, int y, bool pressed) {
  char params[96];
  snprintf(params, sizeof params, "{\"x\":%d,\"y\":%d,\"pressed\":%s}", x, y,
           pressed ? "true" : "false");
  return gate_sim_call("feed_pointer", params);
}

bool gate_sim_tap(int x, int y) {
  return gate_sim_feed(x, y, true) && s_gate->advance(60) && gate_sim_feed(x, y, false) &&
         s_gate->advance(60);
}

bool gate_sim_drag(int x0, int y0, int x1, int y1) {
  for (int k = 0; k <= 7; k++) {
    const int step = k > 6 ? 6 : k;
    if (!gate_sim_feed(x0 + (x1 - x0) * step / 6, y0 + (y1 - y0) * step / 6, k < 7) ||
        !s_gate->advance(k < 7 ? 20 : 60))
      return false;
  }
  return true;
}

FILE *gate_sim_output(const char *file) {
  char path[PATH_MAX];
  snprintf(path, sizeof path, "%s/%s", s_out, file);
  return fopen(path, "w");
}

FILE *gate_sim_input(const char *file) {
  char path[PATH_MAX];
  snprintf(path, sizeof path, "%s/%s", s_out, file);
  return fopen(path, "rb");
}

void gate_sim_remove(const char *file) {
  char path[PATH_MAX];
  snprintf(path, sizeof path, "%s/%s", s_out, file);
  (void)remove(path);
}

bool gate_sim_flag(const char *arg, bool *out) {
  if (strcmp(arg, "0") && strcmp(arg, "1")) return false;
  *out = arg[0] == '1';
  return true;
}

int gate_sim_main(int argc, char **argv, const gate_sim_t *gate) {
  s_gate = gate;
  const char *endpoint = NULL, *api = NULL, *script_path = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--endpoint") && i + 1 < argc) endpoint = argv[++i];
    else if (!strcmp(argv[i], "--api") && i + 1 < argc) api = argv[++i];
    else if (!script_path) script_path = argv[i];
    else if (!s_out) s_out = argv[i];
    else script_path = NULL;
  }
  if (!endpoint || !api || !script_path || !s_out) {
    fprintf(stderr,
            "usage: %s --endpoint tcp://127.0.0.1:PORT --api SOCKET <script> <output-dir>\n",
            argv[0]);
    return 2;
  }
  FILE *script = fopen(script_path, "r");
  mkdir(s_out, 0755);
  s_frames = gate_sim_output("frames.json");
  if (!script || !s_frames || !api_open(api)) {
    fprintf(stderr, "%s: cannot open the script, the output or the API channel\n", gate->name);
    return 2;
  }
  fputs("[", s_frames);
  if (gsp_sim_bridge_open(endpoint, &gate_ui) != ESP_GSP_OK) return 1;
  int status = gate->build(gate_ui) && gate_sim_settle() ? 0 : 1;
  char line[LINE];
  unsigned number = 0;
  while (!status && fgets(line, sizeof line, script)) {
    number++;
    line[strcspn(line, "\r\n")] = 0;
    if (!line[0] || line[0] == '#') continue;
    char *args = strchr(line, ' ');
    if (args) *args++ = 0;
    else args = line + strlen(line);
    if (!gate->execute(line, args)) {
      fprintf(stderr, "%s: %s:%u failed\n", gate->name, script_path, number);
      status = 1;
    }
  }
  fclose(script);
  fputs("\n]\n", s_frames);
  fclose(s_frames);
  if (gate->finish) gate->finish();
  gsp_sim_bridge_close(gate_ui);
  close(s_api);
  return status;
}
