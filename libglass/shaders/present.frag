#version 460

// Кадр оверлея: интерфейс Tesla (буфер RGBA4, texelFetch) поверх размытого кадра игры (backdrop). Фон уже собран и
// размыт видеочипом (capture.frag, затем blur_down/blur_up) и покрывает ровно область панели — отсюда выборка по
// gl_FragCoord/размер панели, одна, с линейной фильтрацией.
// Вода в фоне (tsl::water) лежит между размытым кадром и интерфейсом: поверхность — по высотам воды (поток и рябь),
// которые насчитал процессор; под ней — размытый кадр с преломлением по крутизне волн (против спокойной, наклонённой
// глади), поглощение света по глубине, отражение у поверхности, каустика; поверхность — тонкая светлая кромка с бегущими
// бликами, у стенок — мениск; пена — где ломались волны и падали брызги; брызги — капли-линзы, пузырьки — светлые
// кольца. Всё сглажено по размеру пикселя (fwidth): тонкие линии на наклонной поверхности иначе идут лесенкой.
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uiTex;       // интерфейс, 1:1
layout(binding = 1) uniform sampler2D backdrop;    // размытый кадр игры в половину панели

layout(std140, binding = 0) uniform Params {
    vec4 panel;         // xy — 1/ширина, 1/высота панели
    vec4 misc;          // x — фон есть (0/1)
    vec4 glass;         // x — альфа фона темы под стеклом (0..1), y — насыщенность, z — яркость стекла под подложками
    vec4 water;         // x — сила воды (0 — нет, 1 — во всю; гаснет вместе с окном), y — время, с; z — ширина столбца, px;
                        // w — сколько частиц
    vec4 light;         // x — тяжесть вдоль дна, y — к дну (g); z — уклон спокойной глади (px на px)
    vec4 columns[24];   // высоты воды над дном в 96 ячейках, px
    vec4 drops[24];     // брызги и пузырьки: x, y, радиус (px), w — 1 у пузырька
    vec4 foam[24];      // пена над 96 ячейками, 0..1
};

float heightAt(int i)
{
    i = clamp(i, 0, 95);
    return columns[i >> 2][i & 3];
}

float foamOf(int i)
{
    i = clamp(i, 0, 95);
    return foam[i >> 2][i & 3];
}

// Пена в точке x — между серединами ячеек по прямой.
float foamAt(float x)
{
    const float p = x / water.z - 0.5;
    const float fi = floor(p);
    const int i = int(fi);
    return mix(foamOf(i), foamOf(i + 1), p - fi);
}

// Высота воды в точке x (Catmull-Rom по серединам столбцов) и её уклон d(высота)/dx.
float surfaceHeight(float x, out float slope)
{
    const float p = x / water.z - 0.5;
    const float fi = floor(p);
    const float t = p - fi;
    const int i = int(fi);
    const float p0 = heightAt(i - 1), p1 = heightAt(i), p2 = heightAt(i + 1), p3 = heightAt(i + 2);
    const float a = 2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3;
    const float b = 3.0 * (p1 - p2) + p3 - p0;
    slope = 0.5 * ((p2 - p0) + t * (2.0 * a + 3.0 * t * b)) / water.z;
    return max(p1 + 0.5 * t * (p2 - p0 + t * (a + t * b)), 0.0);
}

float hash(vec2 p)
{
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float noise(vec2 p)
{
    const vec2 i = floor(p), f = fract(p);
    const vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}

// Граница ячеек: расстояние до второй ближней точки минус до первой (точки ячеек бродят со временем) — ноль на стыке.
float cellEdge(vec2 p, float speed, float seed)
{
    const vec2 g = floor(p);
    float f1 = 9.0, f2 = 9.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const vec2 cell = g + vec2(float(x), float(y));
            const vec2 h = fract(sin(vec2(dot(cell, vec2(127.1, 311.7)), dot(cell, vec2(269.5, 183.3))) + seed) * 43758.5453);
            const vec2 pt = cell + 0.5 + 0.4 * vec2(sin(water.y * speed + 6.2831 * h.x), cos(water.y * speed * 0.9 + 6.2831 * h.y));
            const float d = length(p - pt);
            if (d < f1) {
                f2 = f1;
                f1 = d;
            } else if (d < f2) {
                f2 = d;
            }
        }
    }
    return f2 - f1;
}

// Нить сглаживается по размеру пикселя: ширина перехода — не меньше полутора пикселей.
float softLine(float e, float width)
{
    const float aa = max(fwidth(e) * 1.5, 1e-4);
    return 1.0 - smoothstep(0.0, width + aa, e);
}

// Каустика: свет, собранный волнами поверхности в сетку мягких нитей на дне и в толще; координаты изогнуты — нити
// кривые, как в бассейне.
float caustic(vec2 px, float t)
{
    const vec2 w = px + vec2(9.0 * sin(px.y * 0.045 + t * 0.7) + 5.0 * sin(px.y * 0.11 - t * 1.3),
                             9.0 * sin(px.x * 0.050 - t * 0.6) + 5.0 * sin(px.x * 0.13 + t * 1.1));
    const float e1 = cellEdge(w / 52.0, 0.8, 0.0);
    const float e2 = cellEdge(vec2(w.y * 0.7 + w.x * 0.3 + 17.0, w.x * 0.7 - w.y * 0.3 - 9.0) / 29.0, 1.2, 3.7);
    const float l1 = softLine(e1, 0.07);
    const float l2 = softLine(e2, 0.09);
    // Пятна ярче и тусклее — сетка не ровная, как настоящий свет сквозь рябь.
    const float spots = 0.55 + 0.45 * noise(px * 0.012 + vec2(t * 0.11, -t * 0.07));
    return clamp((l1 * l1 * 0.65 + l2 * l2 * 0.35) * spots, 0.0, 1.0);
}

vec3 sampleBackdrop(vec2 px)
{
    vec3 b = texture(backdrop, px * panel.xy).rgb;
    // Размытие гасит насыщенность — вернуть её, как у стекла в системах с размытым фоном.
    const float luma = dot(b, vec3(0.299, 0.587, 0.114));
    return clamp(mix(vec3(luma), b, glass.y), 0.0, 1.0);
}

void main()
{
    const vec2 px = gl_FragCoord.xy;
    const vec4 ui = texelFetch(uiTex, ivec2(px), 0);
    const bool haveBackdrop = misc.x > 0.5;
    const bool haveWater = water.x > 0.001;
    if ((!haveBackdrop && !haveWater) || ui.a <= 0.0) {
        outColor = ui;
        return;
    }
    vec3 b = haveBackdrop ? sampleBackdrop(px) : vec3(0.0);
    // Подложки, таблицы и плашки Tesla рисует поверх фона темы — их альфа выше, чем у фона. Под ними стекло темнее:
    // яркая игра не просвечивает сквозь подложку, и текст на ней читается.
    const float element = smoothstep(glass.x + 0.03, glass.x + 0.25, ui.a);
    float uiAlpha = ui.a;
    float alpha = haveBackdrop ? clamp(ui.a / glass.x, 0.0, 1.0) : ui.a;

    if (haveWater) {
        const float H = 1.0 / panel.y;
        const float Wd = 1.0 / panel.x;
        float slope;
        float height = surfaceHeight(px.x, slope);
        // Мениск: у стенок вода чуть взбирается по стеклу.
        if (height > 1.0) {
            const float l = exp(-px.x / 3.5), r = exp(-(Wd - px.x) / 3.5);
            height += 2.4 * (l + r);
            slope += 2.4 / 3.5 * (r - l);
        }
        const float below = px.y - (H - height);   // > 0 — под поверхностью, px
        // Край воды — переход в полтора пикселя поперёк поверхности (с учётом её наклона), без лесенки.
        const float edgeWidth = 0.75 * sqrt(1.0 + slope * slope);
        // Расстояние до поверхности по нормали: тонкое у поверхности (кромка, пена, отражение) — по нему, иначе на крутой
        // волне оно в sqrt(1+s²) раз тоньше поперёк и рвётся на вертикальные штрихи — ступени.
        const float across = below / sqrt(1.0 + slope * slope);
        const float fo = foamAt(px.x);
        float cover = smoothstep(-edgeWidth, edgeWidth, below) * water.x;
        vec3 w = b;
        if (cover > 0.0 || fo > 0.02) {
            const float t = water.y;
            const float depth = max(below, 0.0);
            // Крутизна волны против спокойной (наклонённой) глади: по ней преломление, блики и сдвиг каустики.
            const float dev = slope - light.z;
            const float reach = exp(-depth / 70.0);
            // У поверхности фон сдвигает волна; в толще — мелкая дрожь света от ряби, которой сверху не видно.
            const vec2 shimmer = vec2(noise(px * vec2(0.045, 0.030) + vec2(t * 0.8, t * 0.5)),
                                      noise(px * vec2(0.030, 0.050) - vec2(t * 0.6, t * 0.9))) - 0.5;
            const vec2 offset = vec2(dev * 30.0, abs(dev) * 6.0) * reach + shimmer * (1.6 * reach + 0.6);
            const vec3 seen = haveBackdrop ? sampleBackdrop(px + offset) : vec3(0.03, 0.07, 0.11);
            // Свет гаснет с глубиной: красный — быстрее всех, вода синеет и зеленеет к дну.
            const vec3 transmit = exp(-vec3(0.0088, 0.0037, 0.0023) * (depth + 6.0));
            const vec3 scatter = vec3(0.02, 0.17, 0.30);
            w = seen * transmit + scatter * (1.0 - transmit);
            // Под самой поверхностью — отражение (полное внутреннее): светлая полоса, гаснет за пару десятков пикселей.
            w = mix(w, vec3(0.62, 0.82, 0.95), 0.28 * exp(-max(across, 0.0) / 6.0));
            // Каустика — слабый свет на стенке за водой: проявляется ниже поверхности, гаснет в глубину, под волной
            // сдвигается (ярче — выходит сетка, как дно бассейна сверху); лучи света сверху — косые полосы.
            w += vec3(0.55, 0.80, 0.95) * caustic(px + vec2(dev * 24.0, 0.0), t) * 0.12 * smoothstep(4.0, 40.0, depth)
                 * exp(-depth / 220.0);
            const float shafts = noise(vec2(px.x * 0.016 + px.y * 0.0055 + t * 0.12, t * 0.04));
            w += vec3(0.42, 0.70, 0.88) * pow(shafts, 3.0) * 0.10 * exp(-depth * 0.008);
            // Кромка: тонкая светлая линия; блики бегут по ней пятнами и ярче на крутых волнах.
            const float sparkle = smoothstep(0.62, 0.95, noise(vec2(px.x * 0.06 + t * 1.3, t * 0.7)));
            const float glint = 0.5 + 0.35 * clamp(abs(dev) * 3.0, 0.0, 1.0) + 0.45 * sparkle;
            const float rim = exp(-(across * across) / 2.0);
            w = mix(w, vec3(0.90, 0.97, 1.0), clamp(rim * glint * 0.85, 0.0, 0.9));
            // Пена — клочья на поверхности и тонким слоем под ней: где ломались волны, куда падали брызги.
            if (fo > 0.02) {
                const float band = smoothstep(-2.5, 0.5, across) * exp(-max(across, 0.0) / 5.0);
                const float patchy = smoothstep(0.42, 0.78, 0.6 * noise(px * 0.21 + vec2(t * 1.7, 0.0)) +
                                                                0.6 * noise(px * 0.07 - vec2(0.0, t)));
                const float f = clamp(fo * band * patchy * 1.4, 0.0, 0.9);
                w = mix(w, vec3(0.96, 0.99, 1.0), f);
                cover = max(cover, f * water.x);
            }
        }
        // Брызги над водой — капли-линзы: фон в них перевёрнут и светлее, сверху слева — блик. Пузырьки в воде — светлое
        // кольцо с бликом, внутри почти прозрачные.
        const int particles = int(water.w);
        for (int i = 0; i < particles; ++i) {
            const vec2 c = drops[i].xy;
            const float r = drops[i].z;
            const vec2 d = px - c;
            const float dist = length(d);
            if (dist > r + 1.5) continue;
            const float inside = smoothstep(r + 0.75, r - 0.75, dist) * water.x;
            const float spot = exp(-dot(d + vec2(r * 0.35), d + vec2(r * 0.35)) / max(r * r * 0.12, 0.5));
            if (drops[i].w > 0.5) {
                const float ring = smoothstep(r - 1.8, r - 0.3, dist);
                const vec3 bubble = mix(w * 1.06 + vec3(0.02, 0.04, 0.05), vec3(0.85, 0.96, 1.0), ring * 0.7) + vec3(spot * 0.55);
                w = mix(w, bubble, inside);
            } else {
                vec3 lens = haveBackdrop ? sampleBackdrop(c - d * 0.8) : vec3(0.1, 0.25, 0.4);
                lens = mix(lens, vec3(0.65, 0.88, 1.0), 0.3) + vec3(spot * 0.65);
                w = mix(w, lens, inside);
            }
            cover = max(cover, inside);
        }
        b = mix(b, w, cover);
        // Над водой фон темы почти снят: вода видна, текст и подложки поверх неё — как были.
        uiAlpha = mix(ui.a, mix(ui.a * 0.25, ui.a, element), cover);
        if (!haveBackdrop) alpha = max(alpha, 0.85 * cover);
    }
    b *= mix(1.0, glass.z, element);
    // Плавный фон в 8 битах даёт полосы — шум в полшага их разбивает.
    const float n = fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715))));
    b += (n - 0.5) * (1.0 / 255.0);
    // Фон темы ложится тонировкой, текст и элементы (альфа ~1) — как есть. Прозрачность по альфе темы: при появлении
    // и исчезновении Tesla уводит её к нулю, и стекло уходит вместе с ней.
    outColor = vec4(mix(b, ui.rgb, uiAlpha), alpha);
}
