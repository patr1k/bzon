/* Generated almanac headers (bzonc), used from C. This file is also compiled as C99
 * (test_generated_c99) to check that the headers do not need C11. */
#include "alm_employees.h"
#include "alm_scene_split.h"
#include "alm_bios.h"           /* --no-data: constants only */
#include "alm_shared.h"         /* unusual names */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "%s:%d: EXPECT(%s) failed\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static char *read_file(const char *rel, size_t *len) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", BZON_SOURCE_DIR, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) { buf[n] = '\0'; *len = (size_t)n; }
    return buf;
}

/* key and key_id must find the same member. */
static void same_member(bzon_cursor obj, const char *key, uint16_t id) {
    bzon_cursor a, b;
    bzon_status sa = bzon_cursor_key(obj, key, &a), sb = bzon_cursor_key_id(obj, id, &b);
    EXPECT(sa == sb);
    if (sa == BZON_OK && sb == BZON_OK) EXPECT(a.payload == b.payload && a.size == b.size);
}

static void version(void) {
    char want[64];
    snprintf(want, sizeof want, "%d.%d.%d%s", BZON_VERSION_MAJOR, BZON_VERSION_MINOR,
             BZON_VERSION_PATCH, BZON_VERSION_PRERELEASE);
    EXPECT(strcmp(bzon_version(), want) == 0);
}

static void employees(void) {
    bzon_almanac *a = NULL;
    EXPECT(alm_employees_load(&a) == BZON_OK);
    if (!a) return;
    EXPECT(bzon_almanac_id(a) == ALM_EMPLOYEES_ID);
    EXPECT(bzon_almanac_fingerprint(a) == ALM_EMPLOYEES_FINGERPRINT);
    EXPECT(ALM_EMPLOYEES_ID == bzon_almanac_id_from_string("samples/employees", 17));
    EXPECT(bzon_almanac_key_count(a) == ALM_EMPLOYEES_KEY_EMPLOYEE_PROJECTS_TASKS_DETAILS_COMPLETIONDATE);
    EXPECT(((uintptr_t)alm_employees_bzal % 8) == 0);

    size_t len;
    char *json = read_file("samples/employees.json", &len);
    EXPECT(json != NULL);
    bzon_buffer bin = { 0 };
    EXPECT(bzon_encode_json(a, json, len, NULL, &bin, NULL) == BZON_OK);
    bzon_reader *r = NULL;
    EXPECT(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL) == BZON_OK);
    if (r) {
        bzon_cursor e, emp, dept, mgr, task, status;
        EXPECT(bzon_cursor_index(bzon_root(r), 0, &e) == BZON_OK);
        same_member(e, "employee", ALM_EMPLOYEES_KEY_EMPLOYEE);
        EXPECT(bzon_cursor_key_id(e, ALM_EMPLOYEES_KEY_EMPLOYEE, &emp) == BZON_OK);
        same_member(emp, "name", ALM_EMPLOYEES_KEY_EMPLOYEE_NAME);
        same_member(emp, "projects", ALM_EMPLOYEES_KEY_EMPLOYEE_PROJECTS);
        EXPECT(bzon_cursor_key_id(emp, ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT, &dept) == BZON_OK);
        same_member(dept, "manager", ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_MANAGER);
        if (bzon_cursor_key_id(dept, ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_MANAGER, &mgr) == BZON_OK)
            same_member(mgr, "name", ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_MANAGER_NAME);
        /* A key id from another object is not a member here. */
        EXPECT(bzon_cursor_key_id(emp, ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_NAME, &mgr) != BZON_OK);

        EXPECT(bzon_cursor_path(e, "/employee/projects/0/tasks/0", &task) == BZON_OK);
        same_member(task, "title", ALM_EMPLOYEES_KEY_EMPLOYEE_PROJECTS_TASKS_TITLE);
        EXPECT(bzon_cursor_key_id(task, ALM_EMPLOYEES_KEY_EMPLOYEE_PROJECTS_TASKS_STATUS, &status) == BZON_OK);
        uint32_t idx;
        const char *name;
        EXPECT(bzon_cursor_enum(status, &idx, &name) == BZON_OK);
        alm_employees_status st = (alm_employees_status)idx;
        EXPECT((st == ALM_EMPLOYEES_STATUS_PENDING && !strcmp(name, "Pending")) ||
               (st == ALM_EMPLOYEES_STATUS_IN_PROGRESS && !strcmp(name, "In Progress")) ||
               (st == ALM_EMPLOYEES_STATUS_COMPLETED && !strcmp(name, "Completed")));
        bzon_reader_close(r);
    }
    bzon_buffer_free(&bin);
    free(json);
    bzon_almanac_free(a);
}

static void scene(void) {
    bzon_almanac *a = NULL;
    EXPECT(alm_scene_split_load(&a) == BZON_OK);
    if (!a) return;
    EXPECT(ALM_SCENE_SPLIT_ID == 0x6d93u && bzon_almanac_id(a) == ALM_SCENE_SPLIT_ID);
    EXPECT(ALM_SCENE_SPLIT_KEY_NODE_NAME == 1 && ALM_SCENE_SPLIT_KEY_NODE_POSITION == 2 &&
           ALM_SCENE_SPLIT_KEY_NODE_MESH == 3 && ALM_SCENE_SPLIT_KEY_NODE_CHILDREN == 4);
    static const char doc[] =
        "{\"name\": \"root\", \"position\": [0, 0, 0], \"mesh\": null,"
        " \"children\": [{\"name\": \"cube\", \"position\": [1, 2, 3], \"mesh\": \"cube.obj\"}]}";
    bzon_buffer bin = { 0 };
    EXPECT(bzon_encode_json(a, doc, sizeof doc - 1, NULL, &bin, NULL) == BZON_OK);
    bzon_reader *r = NULL;
    EXPECT(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL) == BZON_OK);
    if (r) {
        bzon_cursor kids, cube, mesh;
        EXPECT(bzon_cursor_key_id(bzon_root(r), ALM_SCENE_SPLIT_KEY_NODE_CHILDREN, &kids) == BZON_OK);
        EXPECT(bzon_cursor_index(kids, 0, &cube) == BZON_OK);
        EXPECT(bzon_cursor_key_id(cube, ALM_SCENE_SPLIT_KEY_NODE_MESH, &mesh) == BZON_OK);
        const char *s;
        size_t n;
        EXPECT(bzon_cursor_string(mesh, &s, &n) == BZON_OK && n == 8 && !memcmp(s, "cube.obj", 8));
        bzon_reader_close(r);
    }
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

static void bios(void) {
    size_t len;
    char *text = read_file("samples/bios.almanac.json", &len);
    bzon_almanac *a = NULL;
    EXPECT(text && bzon_almanac_from_json(text, len, NULL, &a, NULL) == BZON_OK);
    if (!a) return;
    EXPECT(bzon_almanac_id(a) == ALM_BIOS_ID);
    EXPECT(ALM_BIOS_KEY_NAME == 1 && ALM_BIOS_KEY_LANGUAGE == 2 && ALM_BIOS_KEY_VERSION == 5);
    EXPECT(ALM_BIOS_LANGUAGE_BOSNIAN == 0 && ALM_BIOS_LANGUAGE_SESOTHO_SA_LEBOA == 5 &&
           ALM_BIOS_LANGUAGE_ISIZULU == 9);
    free(text);
    bzon_almanac_free(a);
}

static void shared(void) {
    bzon_almanac *a = NULL;
    EXPECT(alm_shared_load(&a) == BZON_OK);
    /* Equal enums under one name are emitted once; names are cleaned up. */
    alm_shared_status s = ALM_SHARED_STATUS_CLOSED;
    alm_shared_tags t = ALM_SHARED_TAGS_IN_PROGRESS;
    EXPECT(s == 1 && t == 0 && ALM_SHARED_TAGS___ == 1 && ALM_SHARED_TAGS_2ND == 2);
    EXPECT(ALM_SHARED_KEY_9LIVES_X_Y != ALM_SHARED_KEY_9LIVES__TAT);
    bzon_almanac_free(a);
}

int main(void) {
    version();
    employees();
    scene();
    bios();
    shared();
    if (failures) fprintf(stderr, "%d failure(s)\n", failures);
    else printf("ok   generated headers\n");
    return failures ? 1 : 0;
}
