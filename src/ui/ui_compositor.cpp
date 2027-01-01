#include "ui/ui_compositor.h"
#include "common/log.h"
#include "video/gl_program.h"

#include <GLES2/gl2.h>

namespace carplay {

namespace {
constexpr const char* kTag = "ui";

// a_pos spans -1..1; u_rect = clip-space x0,y0,x1,y1; u_uv = matching texture corners.
const char* kVertex =
    "attribute vec2 a_pos;\n"
    "uniform vec4 u_rect;\n"
    "uniform vec4 u_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 t = a_pos * 0.5 + 0.5;\n"
    "  v_uv = mix(u_uv.xy, u_uv.zw, t);\n"
    "  gl_Position = vec4(mix(u_rect.xy, u_rect.zw, t), 0.0, 1.0);\n"
    "}\n";
const char* kTexFragment =
    "precision mediump float;\n"
    "uniform sampler2D u_tex;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_uv); }\n";
// Circle or pill (u_stretch = extra half length), filled or a ring of u_ring width; radius 0 = rectangle.
// All in pixels, v_uv from the centre.
const char* kDotFragment =
    "precision mediump float;\n"
    "uniform vec4 u_color;\n"
    "uniform float u_radius;\n"
    "uniform float u_ring;\n"
    "uniform float u_stretch;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  float a = u_color.a;\n"
    "  if (u_radius > 0.0) {\n"
    "    float d = u_radius - length(vec2(max(abs(v_uv.x) - u_stretch, 0.0), v_uv.y));\n"
    "    a *= clamp(d + 0.5, 0.0, 1.0);\n"
    "    if (u_ring > 0.0) a *= clamp(u_ring - d + 0.5, 0.0, 1.0);\n"
    "  }\n"
    "  gl_FragColor = vec4(u_color.rgb * a, a);\n"
    "}\n";
} // namespace

bool UiCompositor::init() {
    tex_prog_ = link_gl_program(kVertex, kTexFragment);
    dot_prog_ = link_gl_program(kVertex, kDotFragment);
    if (!tex_prog_ || !dot_prog_) {
        LOGE(kTag, "UI shaders unavailable");
        return false;
    }
    tex_u_rect_ = glGetUniformLocation(tex_prog_, "u_rect");
    tex_u_uv_ = glGetUniformLocation(tex_prog_, "u_uv");
    tex_u_tex_ = glGetUniformLocation(tex_prog_, "u_tex");
    dot_u_rect_ = glGetUniformLocation(dot_prog_, "u_rect");
    dot_u_uv_ = glGetUniformLocation(dot_prog_, "u_uv");
    dot_u_color_ = glGetUniformLocation(dot_prog_, "u_color");
    dot_u_radius_ = glGetUniformLocation(dot_prog_, "u_radius");
    dot_u_ring_ = glGetUniformLocation(dot_prog_, "u_ring");
    dot_u_stretch_ = glGetUniformLocation(dot_prog_, "u_stretch");
    return true;
}

void UiCompositor::upload(Texture& t, const Canvas& c) {
    if (!t.id) {
        glGenTextures(1, &t.id);
        glBindTexture(GL_TEXTURE_2D, t.id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (t.w == c.width() && t.h == c.height()) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, c.data());
    } else {
        t.w = c.width();
        t.h = c.height();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, c.data());
    }
}

void UiCompositor::release(Texture& t) {
    if (t.id) glDeleteTextures(1, &t.id);
    t = Texture{};
}

bool UiCompositor::draw(int win_w, int win_h, bool has_video, uint64_t now_ms, float scale) {
    if (!tex_prog_ || !dot_prog_ || win_w <= 0 || win_h <= 0) return false;
    const AppUi::Frame f = ui_.prepare(win_w, win_h, has_video, now_ms);
    if (!f.page) release(page_);
    if (!f.panel) release(panel_);
    if (!f.alert) release(alert_);
    if (!f.page && !f.panel && !f.alert && f.dots.empty()) return false;

    static const GLfloat kQuad[8] = {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
    const float ww = static_cast<float>(win_w), wh = static_cast<float>(win_h);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
    glActiveTexture(GL_TEXTURE0);

    // Everything below is laid out in window pixels; `scale` moves it into the centred content box.
    const float ccx = ww / 2, ccy = wh / 2;
    const auto set_rect = [&](int loc, const RectF& r0) {
        const RectF r{ccx + (r0.x - ccx) * scale, ccy + (r0.y - ccy) * scale,
                      r0.w * scale, r0.h * scale};
        glUniform4f(loc, r.x / ww * 2 - 1, 1 - r.bottom() / wh * 2, r.right() / ww * 2 - 1, 1 - r.y / wh * 2);
    };
    const auto textured = [&](const Texture& t, const RectF& r, float u0, float v0, float u1, float v1) {
        glUseProgram(tex_prog_);
        glBindTexture(GL_TEXTURE_2D, t.id);
        glUniform1i(tex_u_tex_, 0);
        set_rect(tex_u_rect_, r);
        glUniform4f(tex_u_uv_, u0, v1, u1, v0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };
    const auto shape = [&](const RectF& r, float radius, float ring, float stretch, const Color& c) {
        glUseProgram(dot_prog_);
        set_rect(dot_u_rect_, r);
        glUniform4f(dot_u_uv_, -r.w / 2, -r.h / 2, r.w / 2, r.h / 2);
        glUniform4f(dot_u_color_, c.r, c.g, c.b, c.a);
        glUniform1f(dot_u_radius_, radius);
        glUniform1f(dot_u_ring_, ring);
        glUniform1f(dot_u_stretch_, stretch);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };

    if (f.page) {
        if (f.page_changed || !page_.id) upload(page_, *f.page);
        // 1:1 and centred; while the window is being resized the edges simply extend.
        const float mx = (ww - page_.w) / 2 / page_.w, my = (wh - page_.h) / 2 / page_.h;
        textured(page_, {0, 0, ww, wh}, -mx, -my, 1 + mx, 1 + my);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    for (const auto& d : f.dots) {
        const float e = d.radius + 1;
        shape({d.x - d.stretch - e, d.y - e, 2 * (d.stretch + e), 2 * e}, d.radius, d.ring, d.stretch, d.color);
    }
    if (f.panel) {
        if (f.panel_changed || !panel_.id) upload(panel_, *f.panel);
        shape({0, 0, ww, wh}, 0, 0, 0, Color{0, 0, 0, f.dim});
        textured(panel_, f.panel_rect, 0, 0, 1, 1);
    }
    if (f.alert) {
        if (f.alert_changed || !alert_.id) upload(alert_, *f.alert);
        textured(alert_, f.alert_rect, 0, 0, 1, 1);
    }
    glDisable(GL_BLEND);
    return true;
}

void UiCompositor::destroy() {
    release(page_);
    release(panel_);
    release(alert_);
    if (tex_prog_) glDeleteProgram(tex_prog_);
    if (dot_prog_) glDeleteProgram(dot_prog_);
    tex_prog_ = dot_prog_ = 0;
}

} // namespace carplay
