#include "alm_scene.h"

#include <stdio.h>
#include <string.h>

/* A game's own function, with a name libbzon once used: static linking must not clash. */
int json_parse(void);
int json_parse(void) { return 1; }

int main(void) {
    const char json[] = "{\"name\": \"root\", \"position\": [1, 2, 3]}";
    bzon_almanac *alm = NULL;
    bzon_buffer bin = { 0 };
    bzon_reader *r = NULL;
    bzon_cursor c;
    const char *s = "";
    size_t n = 0;
    int ok = json_parse() && alm_scene_load(&alm) == BZON_OK &&
             bzon_encode_json(alm, json, sizeof json - 1, NULL, &bin, NULL) == BZON_OK &&
             bzon_reader_open(alm, bin.data, bin.size, NULL, NULL, &r, NULL) == BZON_OK &&
             bzon_cursor_key_id(bzon_root(r), ALM_SCENE_KEY_NODE_NAME, &c) == BZON_OK &&
             bzon_cursor_string(c, &s, &n) == BZON_OK && n == 4 && memcmp(s, "root", 4) == 0;
    printf("libbzon %s: %s\n", bzon_version(), ok ? "ok" : "FAILED");
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(alm);
    return ok ? 0 : 1;
}
