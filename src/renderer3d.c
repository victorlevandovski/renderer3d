#include <stdlib.h>
#include <string.h>

#include "fast_obj.h"

#include "renderer3d.h"

#include <math.h>

Col3i COL3I_BLACK = {
    .r = 0,
    .g = 0,
    .b = 0,
};

Col3i COL3I_WHITE = {
    .r = 255,
    .g = 255,
    .b = 255,
};

Transform TRANSFORM_ZERO = {
    .position = (Vec3) { .x = 0.0, .y = 0.0, .z = 0.0 },
    .rotation = 0.0,
    .scale = 1.0,
};

void renderer3d_init(const Screen *screen)
{
    z_buffer = malloc(sizeof(double) * screen->width * screen->height);
}

static void render_line(Screen *screen, Vec2i from, Vec2i to, uint32_t c, bool clip)
{
    int dx = abs(to.x - from.x), sx = from.x < to.x ? 1 : -1;
    int dy = abs(to.y - from.y), sy = from.y < to.y ? 1 : -1;
    int err = (dx > dy ? dx : -dy) / 2, e2;
    for (;;) {
        if (from.x >= 0 && from.x < screen->width && from.y >= 0 && from.y < screen->height) {
            int x = from.x - screen->height_2;
            int y = from.y - screen->height_2;
            if (!clip || sqrt(x * x + y * y) <= screen->height_2 - 2) {
                pixel(screen, from.x, from.y) = c;
            }
        }
        if (from.x == to.x && from.y == to.y) {
            break;
        }
        e2 = err;
        if (e2 > -dx) {
            err -= dy;
            from.x += sx;
        }
        if (e2 < dy) {
            err += dx;
            from.y += sy;
        }
    }
}

void renderer3d_compute_camera_transform(const Transform *world_transform, Transform *camera_transform, const Camera *camera)
{
    camera_transform->position = vec3_rotate_xy(
        vec3_subtract(world_transform->position, camera->transform.position),
        -camera->transform.rotation - M_PI_2 * 3
    );
    camera_transform->rotation = world_transform->rotation - camera->transform.rotation - M_PI_2 * 3;
}

static bool renderer3d_is_transformed_object_in_viewport(const Object* object, const Camera *camera)
{
    // behind camera plane
    if (object->camera_transform.position.y + object->radius * object->world_transform.scale < camera->near_plane)
        return false;

    // outside camera cone
    double x = fabs(object->camera_transform.position.x);
    double theta = fabs(camera->fov) * 0.5 * DEG2RAD;
    double d_camera = object->camera_transform.position.y * tan(theta);
    double d_mesh = (x - d_camera) * cos(theta);
    if (d_mesh > object->radius * object->world_transform.scale)
        return false;

    return true;
}

static double viewport_k, viewport_k2;

/* Candidate for performance optimization */
static bool renderer3d_is_triangle_in_viewport(const Triangle *triangle)
{
    double max_y = 0;

    for (int i = 0; i < 3; i++) {
        double d_sq = triangle->vertices[i].vertex.x * triangle->vertices[i].vertex.x + triangle->vertices[i].vertex.z * triangle->vertices[i].vertex.z;
        double r_sq = viewport_k2 * triangle->vertices[i].vertex.y * triangle->vertices[i].vertex.y;

        // vertex is inside the circle
        if (d_sq <= r_sq)
            return true;

        if (triangle->vertices[i].vertex.y > max_y)
            max_y = triangle->vertices[i].vertex.y;
    }

    double radius = max_y * viewport_k;

    return is_outer_points_line_crossing_circle(triangle->vertices[0].vertex, triangle->vertices[1].vertex, radius)
        || is_outer_points_line_crossing_circle(triangle->vertices[1].vertex, triangle->vertices[2].vertex, radius)
        || is_outer_points_line_crossing_circle(triangle->vertices[0].vertex, triangle->vertices[2].vertex, radius);
}

static Mesh *renderer3d_select_lod_mesh(Object *object, Camera *camera, Screen *screen)
{
    double distance = vec3_length(object->camera_transform.position);
    double radius = object->radius * object->world_transform.scale;
    double angular_size = 2.0 * atan(radius / distance);
    double size_pixels = (screen->width * angular_size) / (camera->fov * DEG2RAD);

    // Should be tweaked based on visuals
    if (size_pixels < 16.0 && object->meshes[4] != NULL) return object->meshes[4];
    if (size_pixels < 32.0 && object->meshes[3] != NULL) return object->meshes[3];
    if (size_pixels < 64.0 && object->meshes[2] != NULL) return object->meshes[2];
    if (size_pixels < 128.0 && object->meshes[1] != NULL) return object->meshes[1];

    return object->meshes[0];
}

int renderer3d_compute_render_list(RenderList *render_list, ObjectList *object_list, Camera *camera, Screen *screen)
{
    int num_triangles = 0;
    int num_points = 0;

    // required for discarding invisible triangles
    viewport_k = tan(camera->fov * 0.5 * DEG2RAD);
    viewport_k2 = viewport_k * viewport_k;

    double pixel_angular_resolution = (camera->fov * DEG2RAD) / fmax(screen->width, screen->height);

    for (int o = 0; o < object_list->num_objects; o++) {
        Object *object = object_list->objects[o];

        if (!object->state)
            continue;

        renderer3d_compute_camera_transform(&object->world_transform, &object->camera_transform, camera);

        if (!renderer3d_is_transformed_object_in_viewport(object, camera))
            continue;

        double object_angular_size = 1.0;

        if (object->camera_transform.position.y > 0.0) {
            object_angular_size = (2.0 * object->radius * object->world_transform.scale) / object->camera_transform.position.y;
        }

        // This simplified approach is fine for now, should update to use the actual angular size with current rotation

        if (object_angular_size >= pixel_angular_resolution * 3.0) { /* Proceed with normal render */
            Mesh *mesh = renderer3d_select_lod_mesh(object, camera, screen);

            double rotation_angle = object->world_transform.rotation - camera->transform.rotation;
            double rotation_sin = sin(rotation_angle);
            double rotation_cos = cos(rotation_angle);

            for (int t = 0; t < mesh->num_triangles; t++) {
                // Begin rotating the average normal, rotate only the Y first so we can run a fast discard check
                mesh->triangles_transformed[t].normal.y = mesh->triangles_local[t].normal.x * rotation_sin + mesh->triangles_local[t].normal.y * rotation_cos;

                // Early discard of triangles that point away from camera. The number might need tweaking.
                // Also it is possible to calculate the number per-mesh based on how far it is in front of a camera.
                // Far objects in the middle of the camera may use pretty aggressive values like 0.01-0.05
                if (mesh->triangles_transformed[t].normal.y > 0.5)
                    continue;

                // Finish the average normal rotation
                mesh->triangles_transformed[t].normal.x = mesh->triangles_local[t].normal.x * rotation_cos - mesh->triangles_local[t].normal.y * rotation_sin;

                // Translate/rotate everything else
                for (int v = 0; v < 3; v++) {
                    double x_rotated = mesh->triangles_local[t].vertices[v].vertex.x * rotation_cos - mesh->triangles_local[t].vertices[v].vertex.y * rotation_sin;
                    double y_rotated = mesh->triangles_local[t].vertices[v].vertex.x * rotation_sin + mesh->triangles_local[t].vertices[v].vertex.y * rotation_cos;
                    mesh->triangles_transformed[t].vertices[v].vertex.x = x_rotated * object->world_transform.scale + object->camera_transform.position.x;
                    mesh->triangles_transformed[t].vertices[v].vertex.y = y_rotated * object->world_transform.scale + object->camera_transform.position.y;
                    mesh->triangles_transformed[t].vertices[v].vertex.z = mesh->triangles_local[t].vertices[v].vertex.z * object->world_transform.scale + object->camera_transform.position.z;
                    mesh->triangles_transformed[t].vertices[v].normal.x = mesh->triangles_local[t].vertices[v].normal.x * rotation_cos - mesh->triangles_local[t].vertices[v].normal.y * rotation_sin;
                    mesh->triangles_transformed[t].vertices[v].normal.y = mesh->triangles_local[t].vertices[v].normal.x * rotation_sin + mesh->triangles_local[t].vertices[v].normal.y * rotation_cos;
                }

                // todo: additionally check if mesh is fully in viewport to skip per-triangle check
                if (!renderer3d_is_triangle_in_viewport(&mesh->triangles_transformed[t]))
                    continue;

                mesh->triangles_transformed[t].material = object->material;

                render_list->triangles[num_triangles++] = &mesh->triangles_transformed[t];
            }
        } else { /* Render as a point source */
            object->point_source->vertex.vertex = object->camera_transform.position;
            object->point_source->material = object->material;
            render_list->points[num_points++] = object->point_source;
        }
    }

    render_list->num_triangles = num_triangles;
    render_list->num_points = num_points;

    return num_triangles + num_points;
}

static double viewport_d;

static void renderer3d_rasterize_triangle_wireframe(const Triangle *triangle, Screen *screen)
{
    Vec2i v1 = {(int) triangle->vertices[0].vertex.x, (int) triangle->vertices[0].vertex.y};
    Vec2i v2 = {(int) triangle->vertices[1].vertex.x, (int) triangle->vertices[1].vertex.y};
    Vec2i v3 = {(int) triangle->vertices[2].vertex.x, (int) triangle->vertices[2].vertex.y};

    render_line(screen, v1, v2, WIREFRAME_COLOR, false);
    render_line(screen, v2, v3, WIREFRAME_COLOR, false);
    render_line(screen, v1, v3, WIREFRAME_COLOR, false);
}

static double renderer3d_area(const Vec3 a, const Vec3 b, const Vec3 c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static Col3i renderer3d_get_texel_color(Triangle *triangle, double uv_x, double uv_y)
{
    uint16_t r = 0, g = 0, b = 0;

    for (int i = 0; i < 2; i++) {
        if (triangle->mipmap_multipliers[i] > EPSILON) {
            Bitmap *mipmap = &triangle->material->texture->mipmaps[triangle->mipmap_levels[i]];
            int t_x = (int) (uv_x * mipmap->width);
            int t_y = (int) (uv_y * mipmap->height);
            uint32_t t_color = mipmap->data[(mipmap->height - t_y) * mipmap->width + t_x];
            r += (uint8_t) (((t_color >> 16) & 0xff) * triangle->mipmap_multipliers[i]);
            g += (uint8_t) (((t_color >> 8) & 0xff) * triangle->mipmap_multipliers[i]);
            b += (uint8_t) ((t_color & 0xff) * triangle->mipmap_multipliers[i]);
        }
    }

    return (Col3i) {
        .r = (uint8_t) clamp(r, 0, 255),
        .g = (uint8_t) clamp(g, 0, 255),
        .b = (uint8_t) clamp(b, 0, 255),
    };
}

static void rasterize_triangle_line(Triangle *triangle, Screen *screen, int y, int x_from, int x_to, uint32_t override_color)
{
    if (y < 0 || y >= screen->height) return;
    if (x_from < 0) x_from = 0;
    if (x_to > screen->width - 1) x_to = screen->width - 1;

    if (OVERRIDE_SHADING_COLOR && override_color > 0) {
        for (int x = x_from; x <= x_to; x++) {
            pixel(screen, x, y) = override_color;
        }
        return;
    }

    // We will interpolate the pixels data in the line from the data at x_from and x_to.

    // First, make sure there is no division by zero. Not sure how naive this approach is.
    if (equals_approx(triangle->vertices[0].vertex.z, 0.0)) triangle->vertices[0].vertex.z = EPSILON;
    if (equals_approx(triangle->vertices[1].vertex.z, 0.0)) triangle->vertices[1].vertex.z = EPSILON;
    if (equals_approx(triangle->vertices[2].vertex.z, 0.0)) triangle->vertices[2].vertex.z = EPSILON;

    //
    // Calculate all the stuff for the start point
    //

    double start_weight_0, start_weight_1, start_weight_2;

    if (fabs(triangle->area) > 3.0) {
        Vec3 p = { (double) x_from, (double) y, 0.0 };
        start_weight_0 = renderer3d_area(triangle->vertices[1].vertex, triangle->vertices[2].vertex, p) / triangle->area;
        start_weight_1 = renderer3d_area(triangle->vertices[2].vertex, triangle->vertices[0].vertex, p) / triangle->area;
        start_weight_2 = renderer3d_area(triangle->vertices[0].vertex, triangle->vertices[1].vertex, p) / triangle->area;
    } else {
        // simple approximation for small triangles
        start_weight_0 = start_weight_1 = start_weight_2 = M_1_3;
    }

    double start_w_inv = start_weight_0 * triangle->vertices[0].w_inv + start_weight_1 * triangle->vertices[1].w_inv + start_weight_2 * triangle->vertices[2].w_inv;

    double start_uv_x_w = start_weight_0 * (triangle->vertices[0].uv.x / triangle->vertices[0].vertex.z)
                        + start_weight_1 * (triangle->vertices[1].uv.x / triangle->vertices[1].vertex.z)
                        + start_weight_2 * (triangle->vertices[2].uv.x / triangle->vertices[2].vertex.z);
    double start_uv_y_w = start_weight_0 * (triangle->vertices[0].uv.y / triangle->vertices[0].vertex.z)
                        + start_weight_1 * (triangle->vertices[1].uv.y / triangle->vertices[1].vertex.z)
                        + start_weight_2 * (triangle->vertices[2].uv.y / triangle->vertices[2].vertex.z);

    double start_light_w    = start_weight_0 * triangle->vertices[0].light / triangle->vertices[0].vertex.z
                            + start_weight_1 * triangle->vertices[1].light / triangle->vertices[1].vertex.z
                            + start_weight_2 * triangle->vertices[2].light / triangle->vertices[2].vertex.z;

    //
    // Calculate all the stuff for the end point
    //

    double end_weight_0, end_weight_1, end_weight_2;

    if (fabs(triangle->area) > 3.0) {
        Vec3 p = { (double) x_to, (double) y, 0.0 };
        end_weight_0 = renderer3d_area(triangle->vertices[1].vertex, triangle->vertices[2].vertex, p) / triangle->area;
        end_weight_1 = renderer3d_area(triangle->vertices[2].vertex, triangle->vertices[0].vertex, p) / triangle->area;
        end_weight_2 = renderer3d_area(triangle->vertices[0].vertex, triangle->vertices[1].vertex, p) / triangle->area;
    } else {
        // simple approximation for small triangles
        end_weight_0 = end_weight_1 = end_weight_2 = M_1_3;
    }

    double end_w_inv = end_weight_0 * triangle->vertices[0].w_inv + end_weight_1 * triangle->vertices[1].w_inv + end_weight_2 * triangle->vertices[2].w_inv;

    double end_uv_x_w   = end_weight_0 * (triangle->vertices[0].uv.x / triangle->vertices[0].vertex.z)
                        + end_weight_1 * (triangle->vertices[1].uv.x / triangle->vertices[1].vertex.z)
                        + end_weight_2 * (triangle->vertices[2].uv.x / triangle->vertices[2].vertex.z);
    double end_uv_y_w   = end_weight_0 * (triangle->vertices[0].uv.y / triangle->vertices[0].vertex.z)
                        + end_weight_1 * (triangle->vertices[1].uv.y / triangle->vertices[1].vertex.z)
                        + end_weight_2 * (triangle->vertices[2].uv.y / triangle->vertices[2].vertex.z);

    double end_light_w  = end_weight_0 * triangle->vertices[0].light / triangle->vertices[0].vertex.z
                        + end_weight_1 * triangle->vertices[1].light / triangle->vertices[1].vertex.z
                        + end_weight_2 * triangle->vertices[2].light / triangle->vertices[2].vertex.z;

    /*
     * Let's do the interpolation
     */

    int steps = x_to - x_from + 1;

    double p_w_inv = start_w_inv;
    double w_inv_delta = (end_w_inv - start_w_inv) / steps;

    double p_light_w = start_light_w;
    double light_w_delta = (end_light_w - start_light_w) / steps;

    double p_uv_x_w = start_uv_x_w;
    double uv_x_w_delta = (end_uv_x_w - start_uv_x_w) / steps;

    double p_uv_y_w = start_uv_y_w;
    double uv_y_w_delta = (end_uv_y_w - start_uv_y_w) / steps;


    for (int x = x_from; x <= x_to; x++) {
        if (p_w_inv > 10.0) goto increment_values; // kind of a near plane clipping
        if (z_buffer[screen->width * y + x] > p_w_inv) goto increment_values;

        double light = p_light_w / p_w_inv;
        light = clamp(light, 0.0, 1.0);

        Col3i c3i = COL3I_BLACK;

        if (triangle->material->texture) {
            double uv_x = p_uv_x_w / p_w_inv;
            double uv_y = p_uv_y_w / p_w_inv;

            // Todo: allow UV scaling
            uv_x = clamp(uv_x, 0.0, 1.0);
            uv_y = clamp(uv_y, 0.0, 1.0);

            //Col4i
            Col3i texel_color = renderer3d_get_texel_color(triangle, uv_x, uv_y);
            c3i.r = (uint8_t) floor(light * texel_color.r);
            c3i.g = (uint8_t) floor(light * texel_color.g);
            c3i.b = (uint8_t) floor(light * texel_color.b);
        } else {
            c3i.r = (uint8_t) floor(light * triangle->material->ambient_color.r);
            c3i.g = (uint8_t) floor(light * triangle->material->ambient_color.g);
            c3i.b = (uint8_t) floor(light * triangle->material->ambient_color.b);
        }

        pixel(screen, x, y) = col3i_to_uint32_t(c3i);
        z_buffer[screen->width * y + x] = p_w_inv;

        increment_values:
        p_w_inv += w_inv_delta;
        p_light_w += light_w_delta;
        p_uv_x_w += uv_x_w_delta;
        p_uv_y_w += uv_y_w_delta;
    }
}

static void renderer3d_calculate_triangle_mipmap_levels(Triangle *triangle)
{
    if (!triangle->material->texture) return;

    // pixels

    double x_min = triangle->vertices[0].vertex.x;
    if (triangle->vertices[1].vertex.x < x_min) { x_min = triangle->vertices[1].vertex.x; }
    if (triangle->vertices[2].vertex.x < x_min) { x_min = triangle->vertices[2].vertex.x; }

    double x_max = triangle->vertices[0].vertex.x;
    if (triangle->vertices[1].vertex.x > x_max) { x_max = triangle->vertices[1].vertex.x; }
    if (triangle->vertices[2].vertex.x > x_max) { x_max = triangle->vertices[2].vertex.x; }

    double y_min = triangle->vertices[0].vertex.y;
    if (triangle->vertices[1].vertex.y < y_min) { y_min = triangle->vertices[1].vertex.y; }
    if (triangle->vertices[2].vertex.y < y_min) { y_min = triangle->vertices[2].vertex.y; }

    double y_max = triangle->vertices[0].vertex.y;
    if (triangle->vertices[1].vertex.y > y_max) { y_max = triangle->vertices[1].vertex.y; }
    if (triangle->vertices[2].vertex.y > y_max) { y_max = triangle->vertices[2].vertex.y; }

    // uvs

    double uv_x_min = triangle->vertices[0].uv.x;
    if (triangle->vertices[1].uv.x < uv_x_min) { uv_x_min = triangle->vertices[1].uv.x; }
    if (triangle->vertices[2].uv.x < uv_x_min) { uv_x_min = triangle->vertices[2].uv.x; }

    double uv_x_max = triangle->vertices[0].uv.x;
    if (triangle->vertices[1].uv.x > uv_x_max) { uv_x_max = triangle->vertices[1].uv.x; }
    if (triangle->vertices[2].uv.x > uv_x_max) { uv_x_max = triangle->vertices[2].uv.x; }

    double uv_y_min = triangle->vertices[0].uv.y;
    if (triangle->vertices[1].uv.y < uv_y_min) { uv_y_min = triangle->vertices[1].uv.y; }
    if (triangle->vertices[2].uv.y < uv_y_min) { uv_y_min = triangle->vertices[2].uv.y; }

    double uv_y_max = triangle->vertices[0].uv.y;
    if (triangle->vertices[1].uv.y > uv_y_max) { uv_y_max = triangle->vertices[1].uv.y; }
    if (triangle->vertices[2].uv.y > uv_y_max) { uv_y_max = triangle->vertices[2].uv.y; }

    double d_x = x_max - x_min;
    double d_y = y_max - y_min;
    double d_uv_x = uv_x_max - uv_x_min;
    double d_uv_y = uv_y_max - uv_y_min;

    double pixels = fmax(d_x, d_y);
    double texels = fmax(d_uv_x * triangle->material->texture->mipmaps[0].width, d_uv_y * triangle->material->texture->mipmaps[0].height);

    double lambda =log2(texels / pixels) * 1.1; // 1.25 might be better if 1.1 is too jittery

    if (lambda <= 0.0) {
        triangle->mipmap_levels[0] = 0;
        triangle->mipmap_multipliers[0] = 1.0;
        triangle->mipmap_multipliers[1] = 0.0;
        return;
    }

    int lambda_int = (int) lambda;
    double lambda_fraction = lambda - (int) lambda;

    if (lambda_int < triangle->material->texture->num_mipmaps - 1) {
        triangle->mipmap_levels[0] = lambda_int;
        triangle->mipmap_levels[1] = lambda_int + 1;
        triangle->mipmap_multipliers[0] = 1.0 - lambda_fraction;
        triangle->mipmap_multipliers[1] = lambda_fraction;
        return;
    }

    if (lambda_int < triangle->material->texture->num_mipmaps) {
        triangle->mipmap_levels[0] = lambda_int;
        triangle->mipmap_levels[1] = -1;
        triangle->mipmap_multipliers[0] = 1.0;
        triangle->mipmap_multipliers[1] = 0.0;
        return;
    }

    triangle->mipmap_levels[0] = triangle->material->texture->num_mipmaps - 1;
    triangle->mipmap_levels[1] = -1;
    triangle->mipmap_multipliers[0] = 1.0;
    triangle->mipmap_multipliers[1] = 0.0;
}

static void renderer3d_rasterize_triangle_shaded(Triangle *triangle, Screen *screen)
{
    triangle->vertices[0].w_inv = 1.0 / triangle->vertices[0].vertex.z;
    triangle->vertices[1].w_inv = 1.0 / triangle->vertices[1].vertex.z;
    triangle->vertices[2].w_inv = 1.0 / triangle->vertices[2].vertex.z;
    triangle->w_inv_max = fmax(triangle->vertices[0].w_inv, fmax(triangle->vertices[1].w_inv, triangle->vertices[1].w_inv));

    Vec2 vertices[3];

    for (int v = 0; v < 3; v++) {
        vertices[v] = (Vec2) {
            triangle->vertices[v].vertex.x,
            triangle->vertices[v].vertex.y
        };
    }

    // sort by y
    Vec2 tmp;
    if (vertices[2].y < vertices[1].y) { swap(vertices[1], vertices[2], tmp); }
    if (vertices[1].y < vertices[0].y) { swap(vertices[0], vertices[1], tmp); }
    if (vertices[2].y < vertices[1].y) { swap(vertices[1], vertices[2], tmp); }

    renderer3d_calculate_triangle_mipmap_levels(triangle);

    int dy_01 = ((int) ceil(vertices[1].y) + 0) - (int) ceil(vertices[0].y);
    int dy_12 = ((int) ceil(vertices[2].y) + 0) - (int) ceil(vertices[1].y);

    double x_start, x_end, x_tmp;
    int y_i01 = 0;

    double dx_start = (vertices[2].x - vertices[0].x) / (vertices[2].y - vertices[0].y);

    uint32_t c = 0xffffff;
    uint32_t top_color = c;
    uint32_t bottom_color = c;
    uint32_t top_line_color = c;
    uint32_t bottom_line_color = c;

    if (dy_01 > 0) {
        double dx_end = (vertices[1].x - vertices[0].x) / (vertices[1].y - vertices[0].y);
        int y_start = (int) ceil(vertices[0].y);
        int y_end = (int) ceil(vertices[1].y) - 1;
        for (int y = y_start; y <= y_end; y++) {
            x_start = vertices[0].x + dx_start * y_i01;
            x_end = vertices[0].x + dx_end * y_i01;
            if (x_start > x_end) { swap(x_start, x_end, x_tmp); }
            rasterize_triangle_line(triangle, screen, y, (int) ceil(x_start), (int) ceil(x_end) - 1, top_color);
            y_i01++;
        }
    } else {
        //x_start = vertices[0].x;
        //x_end = vertices[1].x;
        //if (x_start > x_end) { swap(x_start, x_end, x_tmp); }
        //rasterize_triangle_line(triangle, screen, (int) ceil(vertices[0].y), (int) ceil(x_start), (int) ceil(x_end) - 1, top_line_color);
    }

    if (dy_12 > 0) {
        double dx_end = (vertices[2].x - vertices[1].x) / (vertices[2].y - vertices[1].y);
        int y_start = (int) ceil(vertices[1].y);
        int y_end = (int) ceil(vertices[2].y) - 1;
        for (int y = y_start, y_i12 = 0; y <= y_end; y++) {
            x_start = vertices[0].x + dx_start * y_i01;
            x_end = vertices[1].x + dx_end * y_i12;
            if (x_start > x_end) { swap(x_start, x_end, x_tmp); }
            rasterize_triangle_line(triangle, screen, y, (int) ceil(x_start), (int) ceil(x_end) - 1, bottom_color);
            y_i01++;
            y_i12++;
        }
    } else {
        x_start = vertices[1].x;
        x_end = vertices[2].x;
        if (x_start > x_end) { swap(x_start, x_end, x_tmp); }
        rasterize_triangle_line(triangle, screen, (int) ceil(vertices[1].y), (int) ceil(x_start), (int) ceil(x_end) - 1, bottom_line_color);
    }
}

static void renderer3d_rasterize_point_source(PointSource *point, Screen *screen)
{
    point->w_inv = 1.0 / point->vertex.vertex.z;
    int x = (int) ceil(point->vertex.vertex.x);
    int y = (int) ceil(point->vertex.vertex.y) + 1;

    if (x < 0 || x >= screen->width || y < 0 || y >= screen->height) { return; }

    if (z_buffer[screen->width * y + x] > point->w_inv) return;
    pixel(screen, x, y) = col3i_to_uint32_t(COL3I_WHITE);
    z_buffer[screen->width * y + x] = point->w_inv;
}

void renderer3d_compute_triangle_lighting(Triangle *triangle, const LightList *light_list)
{
    if (triangle->material->ambient_lighting > 0.0) {
        for (int v = 0; v < 3; v++) {
            triangle->vertices[v].light = 0.0;
            for (int l = 0; l < light_list->num_lights; l++) {
                triangle->vertices[v].light += triangle->material->ambient_lighting + pow((light_list->lights[l]->normal.x * triangle->vertices[v].normal.x + light_list->lights[l]->normal.y * triangle->vertices[v].normal.y + light_list->lights[l]->normal.z * triangle->vertices[v].normal.z + 1.0) * 0.5, 2);
            }
            triangle->vertices[v].light = clamp(triangle->vertices[v].light, 0.0, 1.0);
        }
    } else {
        for (int v = 0; v < 3; v++) {
            triangle->vertices[v].light = 0.0;
            for (int l = 0; l < light_list->num_lights; l++) {
                triangle->vertices[v].light += fmax(0.0, light_list->lights[l]->normal.x * triangle->vertices[v].normal.x + light_list->lights[l]->normal.y * triangle->vertices[v].normal.y + light_list->lights[l]->normal.z * triangle->vertices[v].normal.z);
            }
            triangle->vertices[v].light = clamp(triangle->vertices[v].light, 0.0, 1.0);
        }
    }
}

void renderer3d_compute_triangle_for_rasterization(Triangle *triangle, Camera *camera, Screen *screen)
{
    for (int v = 0; v < 3; v++) {
        double x_screen = viewport_d * triangle->vertices[v].vertex.x / triangle->vertices[v].vertex.y + (double) screen->width_2;
        double y_screen = viewport_d * triangle->vertices[v].vertex.z / triangle->vertices[v].vertex.y + (double) screen->height_2;

        triangle->vertices[v].vertex.z = triangle->vertices[v].vertex.y; // used as w
        triangle->vertices[v].vertex.x = x_screen;
        triangle->vertices[v].vertex.y = y_screen;
    }
}

static void renderer3d_compute_point_source_for_rasterization(PointSource *point, Camera *camera, Screen *screen)
{
    double x_screen = viewport_d * point->vertex.vertex.x / point->vertex.vertex.y + (double) screen->width_2;
    double y_screen = viewport_d * point->vertex.vertex.z / point->vertex.vertex.y + (double) screen->height_2;

    point->vertex.vertex.z = point->vertex.vertex.y; // used as w
    point->vertex.vertex.x = x_screen;
    point->vertex.vertex.y = y_screen;
}

void renderer3d_render_triangle(Triangle *triangle, Screen *screen)
{
    renderer3d_rasterize_triangle_shaded(triangle, screen);
    //renderer3d_rasterize_triangle_wireframe(triangle, screen);
}

void renderer3d_render(const RenderList *render_list, LightList *light_list, Camera *camera, Screen *screen)
{
    memset(z_buffer, 0, screen->width * screen->height * sizeof(double));

    //renderer3d_render_background(camera, screen);

    viewport_d = 1.0 / tan(camera->fov * DEG2RAD * 0.5);
    viewport_d *= screen->height_2;

    // Calculate direct lights normals
    for (int l = 0; l < light_list->num_lights; l++) {
        renderer3d_compute_camera_transform(&light_list->lights[l]->world_transform, &light_list->lights[l]->camera_transform, camera);
        light_list->lights[l]->normal = (Vec3) {
            .x = -cos(light_list->lights[l]->camera_transform.rotation),
            .y = -sin(light_list->lights[l]->camera_transform.rotation),
            .z = 0
        };
    }

    for (int t = 0; t < render_list->num_triangles; t++) {
        Triangle *triangle = render_list->triangles[t];

        renderer3d_compute_triangle_for_rasterization(triangle, camera, screen);

        triangle->area = renderer3d_area(triangle->vertices[0].vertex, triangle->vertices[1].vertex, triangle->vertices[2].vertex);
        if (triangle->area < 0.0) continue;

        renderer3d_compute_triangle_lighting(triangle, light_list);
        renderer3d_render_triangle(triangle, screen);
    }

    for (int p = 0; p < render_list->num_points; p++) {
        PointSource *point = render_list->points[p];
        renderer3d_compute_point_source_for_rasterization(point, camera, screen);
        renderer3d_rasterize_point_source(point, screen);
    }

    if (0)
    for (int i = 0; i < 10000; i++) {
        int x = rand_between(0, screen->width - 1);
        int y = rand_between(0, screen->height - 1);
        int intensity = rand_between(0, 48);
        uint32_t p = pixel(screen, x, y);
        Col3i c = uint32_t_to_col3i(p);
        c.r = c.r > 128 ? mini(c.r + intensity, 255) : mini(c.r + intensity * 2, 255);
        c.g = c.g > 128 ? mini(c.g + intensity, 255) : mini(c.g + intensity * 2, 255);
        c.b = c.b > 128 ? mini(c.b + intensity, 255) : mini(c.b + intensity * 2, 255);
        pixel(screen, x, y) = col3i_to_uint32_t(c);
    }
}

static int random_seed = 0;

static float renderer3d_random_float(float min, float max)
{
    double number = 99998311.0 / (random_seed * 7.0);
    random_seed += 7;
    double fraction = number - ((int) number);

    return min + (float) ((max - min) * fraction);
}

void renderer3d_render_background(Camera *camera, Screen *screen)
{
    int section_deg = 1;
    int num_sections = 360;
    float section_pixels = screen->width / camera->fov * section_deg;
    float max_v_fov = 60.0f;

    double theta = ceil(camera->fov * 0.5);
    int num_sections_in_half_view = (int) ceil(theta / section_deg);

    double current_view_deg = fmod(camera->transform.rotation * RAD2DEG, num_sections);
    if (current_view_deg < 0.0) current_view_deg += 360;
    current_view_deg = 360 - current_view_deg;

    double current_view_fraction_deg = current_view_deg - (int) current_view_deg;

    int central_section = (int) (current_view_deg / section_deg);

    int section_from = mini(central_section - num_sections_in_half_view, central_section + num_sections_in_half_view);
    int section_to = maxi(central_section + num_sections_in_half_view, central_section + num_sections_in_half_view);

    int first_section_x_from = screen->width_2 - current_view_fraction_deg * section_pixels - num_sections_in_half_view * section_pixels;

    for (int i = section_from, step = 0; i <= section_to; i++, step++) {
        int section = i;
        if (section < 0) section += num_sections;
        if (section >= num_sections) section -= num_sections;

        random_seed = section;

        for (int s = 0; s < 100; s++) {
            float x = renderer3d_random_float(0, (float) section_deg);
            float y = renderer3d_random_float(-max_v_fov, max_v_fov);
            uint8_t intensity = (uint8_t) renderer3d_random_float(1, 255);
            float r_multiplier = renderer3d_random_float(0.8, 1.0);
            float g_multiplier = renderer3d_random_float(0.8, 1.0);
            float b_multiplier = renderer3d_random_float(0.8, 1.0);

            if (y < -theta || y > theta) continue; // Outside the current fov

            intensity *= remap(1.0, 30.0, 1.0, 0.4, camera->fov);

            Col3i c = {
                .r = intensity * r_multiplier,
                .g = intensity * g_multiplier,
                .b = intensity * b_multiplier,
            };

            int px = first_section_x_from + section_pixels * step + x * section_pixels;
            int py = screen->height_2 + y * section_pixels;

            if (px >= 0 && px < screen->width && py >= 0 && py < screen->height) {
                pixel(screen, px, py) = col3i_to_uint32_t(c);
            }
        }
    }
}