#pragma once

#include <stdint.h>

#include "lib/lib_math.h"

#define OBJECT_LIST_MAX_OBJECTS 1024
#define MESH_LOD_MAX_LEVELS 4
#define LIGHT_LIST_MAX_LIGHTS 4
#define RENDER_LIST_MAX_TRIANGLES 32768
#define RENDER_LIST_MAX_POINTS 1024

#define WIREFRAME_COLOR 0x7744bb
#define OVERRIDE_SHADING_COLOR 0

typedef struct {
    uint32_t *buffer;
    int width;
    int height;
    int width_2;
    int height_2;
} Screen;

typedef struct {
    uint8_t r, g, b;
} Col3i;

typedef struct {
    uint8_t r, g, b, a;
} Col4i;

typedef struct {
    uint32_t *data;
    unsigned int width;
    unsigned int height;
} Bitmap;

typedef struct {
    Bitmap mipmaps[12]; // up to 2k
    int num_mipmaps;
} Texture;

typedef struct {
    Texture *texture;
    Col3i ambient_color;
    double ambient_lighting;
} Material;

typedef struct {
    Vec3 vertex; // z used as w after vertex is projected on screen
    Vec3 normal;
    Vec2 uv;
    double w_inv;
    double light;
    int attributes;
} Vertex;

typedef struct {
    Vertex vertices[3];
    Vec3 normal;
    double w_inv_max;
    double area;
    int attributes;
    Material *material;
    int mipmap_levels[2]; // levels point to indices of mipmaps to use
    double mipmap_multipliers[2]; // multipliers define how much of each mipmap to apply to a final texel color, add up to 1.0
} Triangle;

typedef struct {
    Vertex vertex;
    Material *material;
    double w_inv;
    double light;
    int attributes;
} PointSource;

typedef struct {
    Vec3 position;
    double rotation;
    double scale;
} Transform;

extern Transform TRANSFORM_ZERO;

typedef struct {
    int id;
    Triangle *triangles_local;
    Triangle *triangles_transformed;
    unsigned int num_triangles;
    double radius;
} Mesh;

typedef struct {
    Mesh *meshes[1 + MESH_LOD_MAX_LEVELS]; // main mesh + optional LOD meshes
    unsigned int num_lod_meshes;
    PointSource *point_source; // render as a single point if object is too far away
    Material *material;
    Transform world_transform;
    Transform camera_transform;
    double radius;
    int state;
    int attributes;
} Object;

typedef struct {
    Object *objects[OBJECT_LIST_MAX_OBJECTS];
    unsigned int num_objects;
} ObjectList;

typedef struct {
    Transform world_transform;
    Transform camera_transform;
    Vec3 normal;
    double brightness;
    int state;
} Light;

typedef struct {
    Light *lights[LIGHT_LIST_MAX_LIGHTS];
    unsigned int num_lights;
} LightList;

typedef struct {
    Triangle *triangles[RENDER_LIST_MAX_TRIANGLES];
    PointSource *points[RENDER_LIST_MAX_POINTS];
    unsigned int num_triangles;
    unsigned int num_points;
} RenderList;

typedef struct {
    Transform transform;
    double fov;
    double near_plane;
} Camera;

extern Col3i COL3I_BLACK;
extern Col3i COL3I_WHITE;

static double *z_buffer;

#define pixel(s, x, y) ((s)->buffer[(((s)->height - (y) - 1) * (s)->width) + (x)])

#define col3i_to_uint32_t(c) (((uint32_t) (c).r << 16) | ((uint32_t) (c).g << 8) | (c).b)
#define col4i_to_uint32_t(c) (((uint32_t) (c).a << 24) | ((uint32_t) (c).r << 16) | ((uint32_t) (c).g << 8) | (c).b)
#define uint32_t_to_col3i(u) ((Col3i) { .r = (uint8_t) (((u) >> 16) & 0xff), .g = (uint8_t) (((u) >> 8) & 0xff), .b = (uint8_t) ((u) & 0xff) })
#define uint32_t_to_col4i(u) ((Col4i) { .r = (uint8_t) (((u) >> 16) & 0xff), .g = (uint8_t) (((u) >> 8) & 0xff), .b = (uint8_t) ((u) & 0xff), .a = (uint8_t) (((u) >> 24) & 0xff) })

Mesh* renderer3d_load_mesh(char* filename);
Texture* renderer3d_shader_load_texture(char* filename);
Object* renderer3d_load_object(char* filename);

void renderer3d_init(const Screen *screen);
void renderer3d_compute_camera_transform(const Transform *world_transform, Transform *camera_transform, const Camera *camera);
int renderer3d_compute_render_list(RenderList *render_list, ObjectList *object_list, Camera *camera, Screen *screen);
void renderer3d_compute_triangle_lighting(Triangle *triangle, const LightList *light_list);
void renderer3d_compute_triangle_for_rasterization(Triangle *triangle, Camera *camera, Screen *screen);
void renderer3d_render_triangle(Triangle *triangle, Screen *screen);
void renderer3d_render(const RenderList *render_list, LightList *light_list, Camera *camera, Screen *screen);
void renderer3d_render_background(Camera *camera, Screen *screen);
