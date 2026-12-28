#include "core/render.hpp"

#include "core/atomic.hpp"
#include "core/explanation.hpp"
#include "core/hud.hpp"
#include "core/images.hpp"
#include "core/panel.hpp"
#include "core/play.hpp"
#include "core/phone.hpp"
#include "core/view.hpp"
#include "core/widget.hpp"
#include "ol/feature.hpp"
#include "ol/game.hpp"
#include "ol/gfx.hpp"
#include "ol/log.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

constexpr uint32_t white = 0xFFFFFF;
constexpr uint32_t disabledColor = 0x8C8C8C;
constexpr uint32_t noteColor = 0xA8A8A8;
constexpr double backdropAlpha = 0.60; /* behind what stands outside of the panel */

/* Panel layout in stage units at a scale of 100%. */
constexpr float textSize = 34.0F;
constexpr float headingSize = 32.0F;
constexpr float paddingLeft = 13.7F;
constexpr float paddingRight = 17.1F;
constexpr float labelAfterIcon = 72.5F;
constexpr float edgeThickness = 2.45F; /* of a bar */

/* Text for one text field. */
class Html {
  public:
    Html(Align align, const TextSpan &span) {
        TextWriter out(text_);
        writeHtmlLine(out, align, {&span, 1});
    }

    Html(const TextSpan &name, int32_t position, int32_t count) {
        TextWriter out(text_);
        writeHtmlChoice(out, name, position, count);
    }

    [[nodiscard]] const char *text() const { return text_; }

  private:
    char text_[htmlCapacity];
};

double opacity(int32_t percent) {
    return static_cast<double>(percent) * 0.01;
}

/* Text of a bar. */
TextSpan titleSpan(const Theme &theme, const char *text, int32_t size) {
    return {
        .text = text,
        .size = size,
        .color = colorOf(theme, ColoredPart::TitleText),
        .font = static_cast<TextFont>(theme.titleFont),
    };
}

/* How the texts of all rows look. */
struct RowStyle {
    uint32_t heading;
    uint32_t label;
    uint32_t value;
    TextFont font;
};

/* A line of text goes in the middle of a box. */
Box textLine(const Box &box, int32_t size) {
    constexpr float lineHeight = 1.45F; /* of the font size */
    return box.moved(0.0F, (box.height - (static_cast<float>(size) * lineHeight)) * 0.5F);
}

int32_t fontSize(const Panel &panel, float size) {
    return static_cast<int32_t>(panel.content * size);
}

/* The objects of one row. */
struct RowObjects {
    gfx::Text label;
    gfx::Text value;
    gfx::Image iconBack;
    gfx::Image icon;
    gfx::Tint iconTint;
    uint32_t iconColor = 0;

    bool createIcons(const gfx::Object &menu) {
        return iconBack.create(menu) && icon.create(menu) && iconTint.create(icon.object());
    }

    bool createTexts(const gfx::Object &menu, const gfx::TextShadow &shadow) {
        return label.create(menu, shadow) && value.create(menu, shadow);
    }

    void hideIcon() const {
        icon.hide();
        iconBack.hide();
    }

    void hide() const {
        label.setVisible(false);
        value.setVisible(false);
        hideIcon();
    }

    void updateIcon(const Panel &panel, const Box &box, const Icon &look);
    void updateHeading(const RowPainter &painter, const RowStyle &style, int32_t index, const ViewRow &row) const;
    void update(const RowPainter &painter, const RowStyle &style, int32_t index, const ViewRow &row);

  private:
    void updateValue(const RowPainter &painter, const RowStyle &style, int32_t index, const ViewRow &row,
                     float labelEnd) const;
    void showChoice(const Box &box, const TextSpan &name, const ViewRow &row, float space) const;
};

void showIcon(gfx::Image &image, uint32_t texture, const Box &box) {
    if (texture == 0) {
        image.hide();
        return;
    }
    image.show(iconUrl(texture).text(), texture);
    image.poll();
    image.place(box);
}

void RowObjects::updateIcon(const Panel &panel, const Box &box, const Icon &look) {
    const float size = panel.content * 42.75F;
    const Box place = {
        .x = box.x + (panel.scale * 36.7F) - (size * 0.5F),
        .y = box.y + ((box.height - size) * 0.5F),
        .width = size,
        .height = size,
    };
    showIcon(iconBack, look.back, place);
    showIcon(icon, look.texture, place);
    if (iconColor != look.color) {
        iconColor = look.color;
        iconTint.set(look.color ? look.color : white);
    }
}

void RowObjects::updateHeading(const RowPainter &painter, const RowStyle &style, int32_t index,
                               const ViewRow &row) const {
    const Panel &panel = painter.panel();
    const int32_t size = fontSize(panel, headingSize);
    const Html html(Align::Center, {.text = row.label, .size = size, .color = style.heading, .font = style.font});
    label.place(html.text(), textLine(panel.row(index), size));
    value.setVisible(false);
    hideIcon();
    painter.drawHeadingLines(index, label.textWidth());
}

/* Shows a choice with its position, or only one of them when both would cover the label. */
void RowObjects::showChoice(const Box &box, const TextSpan &name, const ViewRow &row, float space) const {
    const float gap = static_cast<float>(name.size) * 0.4F;
    const auto fits = [&] { return value.textWidth() + gap < space; };
    if (row.choices > 0) {
        value.place(Html(name, row.position, row.choices).text(), box);
        if (fits()) {
            return;
        }
    }
    value.place(Html(Align::Right, name).text(), box, name.text[0] != '\0');
    if (fits()) {
        return;
    }
    if (row.choices == 0) {
        value.setVisible(false);
        return;
    }
    const TextSpan none = {.text = "", .size = name.size, .color = name.color};
    value.place(Html(none, row.position, row.choices).text(), box);
    value.setVisible(fits());
}

/* The value and the control. `labelEnd` is where the label ends. */
void RowObjects::updateValue(const RowPainter &painter, const RowStyle &style, int32_t index, const ViewRow &row,
                             float labelEnd) const {
    const Panel &panel = painter.panel();
    const int32_t size = fontSize(panel, textSize);
    const TextSpan text = {
        .text = row.value,
        .size = size,
        .color = row.disabled ? disabledColor : style.value,
        .font = style.font,
    };
    Align align = Align::Right;
    Box box = textLine(panel.row(index), size);
    const float right = box.right();
    box.width -= panel.scale * paddingRight;
    switch (row.control) {
    case Control::Submenu:
        painter.drawSubmenuArrow(index);
        break;
    case Control::Switch:
        painter.drawSwitch(index, row.on);
        break;
    case Control::Slider:
        painter.drawSlider(index, labelEnd, row.fill);
        align = Align::Center;
        box.width = 2.0F * panel.scale * RowPainter::sliderTextMiddle;
        box.x = right - box.width;
        break;
    case Control::Choice:
        painter.drawChoiceArrows(index);
        box.width = right - box.x - (panel.scale * RowPainter::choiceTextEnd);
        showChoice(box, text, row, box.right() - labelEnd);
        return;
    default:
        break;
    }
    value.place(Html(align, text).text(), box, row.value[0] != '\0');
}

void RowObjects::update(const RowPainter &painter, const RowStyle &style, int32_t index, const ViewRow &row) {
    const Panel &panel = painter.panel();
    const Box box = panel.row(index);
    const int32_t size = fontSize(panel, textSize);
    const float indent = panel.scale * (row.icon.texture != 0 ? labelAfterIcon : paddingLeft);
    updateIcon(panel, box, row.icon);

    Box text = textLine(box, size);
    text.x += indent;
    text.width -= indent + (panel.scale * paddingRight);
    label.place(
        Html(Align::Left,
             {.text = row.label, .size = size, .color = row.disabled ? disabledColor : style.label, .font = style.font})
            .text(),
        text);
    const float labelEnd = text.x + label.textWidth();
    updateValue(painter, style, index, row, row.changed ? painter.drawChangedDot(index, labelEnd) : labelEnd);
}

/* The three texts of a title bar. */
struct TitleTexts {
    gfx::Text left;
    gfx::Text middle;
    gfx::Text right;

    bool create(const gfx::Object &menu, const gfx::TextShadow &shadow) {
        return left.create(menu, shadow) && middle.create(menu, shadow) && right.create(menu, shadow);
    }

    void hide() const {
        left.setVisible(false);
        middle.setVisible(false);
        right.setVisible(false);
    }

    void place(const Panel &panel, const Theme &theme, const char *leftText, const char *middleText,
               const char *rightText) const;
};

void TitleTexts::place(const Panel &panel, const Theme &theme, const char *leftText, const char *middleText,
                       const char *rightText) const {
    const int32_t size = fontSize(panel, textSize);
    const Box line = textLine(panel.titleBar, size);
    Box leftBox = line;
    leftBox.x += panel.scale * paddingLeft;
    leftBox.width *= 0.4F;
    Box rightBox = line;
    rightBox.x += line.width * 0.6F;
    rightBox.width = (line.width * 0.4F) - (panel.scale * paddingRight);
    const auto html = [&](Align align, const char *text) { return Html(align, titleSpan(theme, text, size)); };
    left.place(html(Align::Left, leftText).text(), leftBox);
    middle.place(html(Align::Center, middleText).text(), line, middleText[0] != '\0');
    right.place(html(Align::Right, rightText).text(), rightBox);
}

/* What is cut to the shape of a panel. */
struct PanelArt {
    gfx::MaskedLayer layer;
    gfx::Shape bars; /* behind the title and the selected row */
    gfx::Image header;
    gfx::Image footer;

    bool create(const gfx::Object &menu) {
        if (!layer.create(menu) || !bars.create(layer) || !header.create(layer) || !footer.create(layer)) {
            return false;
        }
        header.show(urls::header);
        footer.show(urls::footer);
        return true;
    }

    bool load() {
        header.poll();
        footer.poll();
        return header.isLoaded() && footer.isLoaded();
    }
};

/* What one button does. */
struct HintObjects {
    gfx::ButtonIcon icon;
    gfx::Text text;
    float width = 0.0F; /* of the text */
};

void showPart(const gfx::Image &image, const Box &box, bool visible) {
    if (visible) {
        image.place(box);
    } else {
        image.hide();
    }
}

/* Where an image goes that keeps its shape. The panel cuts off what is too wide. */
Box filled(const Box &box, float imageWidth, float imageHeight) {
    const float width = box.height * imageWidth / imageHeight;
    if (width <= box.width) {
        return box;
    }
    return {.x = box.x - ((width - box.width) * 0.5F), .y = box.y, .width = width, .height = box.height};
}

/* Everything the menu has in the movie. The game destroys it together with the movie. */
class MenuObjects {
  public:
    /* Builds the objects, unless they are there. The game may still be setting up its HUD, in which case building
     * works a moment later. */
    bool prepare();

    /* The objects are gone with their movie, so they are forgotten rather than released. */
    void forget() { __builtin_memset(static_cast<void *>(this), 0, sizeof *this); }

    /* Loads what is not there yet. Returns whether the menu can be shown. */
    bool loadImages();

    void updateOverlay(const Overlay &overlay);
    void updateMenu(const View &view);
    void hideMenu() const { menu_.setVisible(false); }

  private:
    bool build();
    bool buildBackground();
    bool buildFront();
    bool buildCard();

    void clearPanels() const;
    void drawPanel(const Panel &panel, const PanelArt &art, const Theme &theme) const;
    void useColors(const Theme &theme, ColoredPart left, ColoredPart right, double alpha) const;
    void updateCategories(const Panel &page, const View &view, const RowStyle &style);
    void updateHints(const Panel &panel, const View &view);
    void drawStrip(const Box &box, const Panel &panel, const Theme &theme) const;
    float placeHints(const Box &line, const View &view, float size);
    void updateCategoryButtons(const Panel &panel, const Theme &theme);
    void drawBar(const gfx::Shape &shape, const Box &box) const;
    void drawEdges(const gfx::Shape &shape, const Box &box, float thickness) const;
    void drawPageEdges(const Panel &panel, const Theme &theme) const;
    void drawBars(const gfx::Shape &shape, const Panel &panel, const Theme &theme, List<const ViewRow> rows) const;
    void updateCard(const Panel &panel, const View &view) const;

    gfx::Object root_;
    gfx::Object menu_;
    gfx::Shape shadowShape_;
    gfx::MaskedLayer blurLayer_; /* the blurred scene, cut to the panel */
    gfx::Image blur_;
    gfx::Tint blurTint_;
    gfx::Shape sheet_; /* over the blurred scene */
    PanelArt art_;
    PanelArt categoriesArt_;
    gfx::Shape marks_; /* the controls on the rows; see widget.hpp */
    gfx::Gradient gradient_;
    gfx::TextShadow textShadow_;
    TitleTexts title_;
    TitleTexts categoriesTitle_;
    HintObjects hints_[Hints::most];
    ExplanationText explanation_;
    gfx::ButtonIcon categoryButtons_[2]; /* L1 and R1 */
    RowObjects rows_[mostRows];
    RowObjects categories_[mostRows];
    gfx::MaskedLayer cardLayer_; /* the bars around the preview picture */
    gfx::Shape cardSheet_;       /* behind the texts, and behind a picture with holes */
    gfx::Text cardTexts_[2];     /* title and caption */
    gfx::Text overlay_[mostOverlayLines];
    int32_t overlayUsed_ = 0; /* how many lines have had a text; the others show nothing */
    bool ready_ = false;
    uint32_t failures_ = 0; /* how often building it failed */
    uint32_t retryAt_ = 0;  /* the frame */
};

bool MenuObjects::prepare() {
    constexpr uint32_t mostTries = 20;
    constexpr uint32_t retryFrames = 60;
    if (ready_) {
        return true;
    }
    const uint32_t failures = failures_;
    const bool tooEarly = failures > 0 && static_cast<int32_t>(frameNumber() - retryAt_) < 0;
    if (failures >= mostTries || tooEarly) {
        return false;
    }
    ready_ = build();
    if (ready_) {
        log("[ol] gfx ui ready");
        return true;
    }
    forget();
    failures_ = failures + 1;
    retryAt_ = frameNumber() + retryFrames;
    return false;
}

/* What is added first is behind the rest, so the overlay is below the menu. */
bool MenuObjects::build() {
    if (!root_.openRoot() || !menu_.create("flash.display.Sprite") || !textShadow_.create()) {
        log("[ol] gfx root failed");
        return false;
    }
    for (gfx::Text &line : overlay_) {
        if (!line.create(root_, textShadow_)) {
            log("[ol] gfx overlay text failed");
            return false;
        }
    }
    if (!root_.addChild(menu_) || !buildBackground()) {
        log("[ol] gfx background failed");
        return false;
    }
    if (!buildFront()) {
        log("[ol] gfx rows failed");
        return false;
    }
    if (!buildCard()) {
        log("[ol] gfx preview card failed");
        return false;
    }
    hideMenu();
    return true;
}

bool MenuObjects::buildBackground() {
    constexpr double blurBrightness = 0.45;
    if (!shadowShape_.create(menu_) || !blurLayer_.create(menu_) || !blur_.create(blurLayer_) ||
        !blurTint_.create(blurLayer_) || !sheet_.create(menu_)) {
        return false;
    }
    blurTint_.set(blurBrightness, blurBrightness, blurBrightness);
    blur_.show(urls::blur);

    return categoriesArt_.create(menu_) && art_.create(menu_);
}

bool MenuObjects::buildFront() {
    for (int32_t i = 0; i < mostRows; i++) {
        if (!rows_[i].createIcons(menu_) || !categories_[i].createIcons(menu_)) {
            return false;
        }
    }
    if (!marks_.create(menu_) || !gradient_.create() || !title_.create(menu_, textShadow_) ||
        !categoriesTitle_.create(menu_, textShadow_)) {
        return false;
    }
    for (HintObjects &hint : hints_) {
        if (!hint.text.create(menu_, textShadow_)) {
            return false;
        }
    }
    if (!explanation_.create(menu_, textShadow_)) {
        return false;
    }
    for (int32_t i = 0; i < mostRows; i++) {
        if (!rows_[i].createTexts(menu_, textShadow_) || !categories_[i].createTexts(menu_, textShadow_)) {
            return false;
        }
    }
    return true;
}

bool MenuObjects::buildCard() {
    return cardLayer_.create(menu_) && cardSheet_.create(cardLayer_) && cardTexts_[0].create(menu_, textShadow_) &&
           cardTexts_[1].create(menu_, textShadow_);
}

bool MenuObjects::loadImages() {
    const bool hasArt = art_.load();
    const bool hasCategoriesArt = categoriesArt_.load();
    blur_.poll();
    return hasArt && hasCategoriesArt && blur_.isLoaded();
}

/* For what is drawn with the gradient from now on. */
void MenuObjects::useColors(const Theme &theme, ColoredPart left, ColoredPart right, double alpha) const {
    gradient_.setColors({.left = colorOf(theme, left), .right = colorOf(theme, right)}, alpha);
}

void MenuObjects::clearPanels() const {
    shadowShape_.clear();
    blurLayer_.mask().clear();
    sheet_.clear();
    blur_.place({.x = 0.0F, .y = 0.0F, .width = stageWidth, .height = stageHeight});
}

/* A tinted sheet over the blurred scene, on a soft black shadow that falls slightly downwards. */
void MenuObjects::drawPanel(const Panel &panel, const PanelArt &art, const Theme &theme) const {
    constexpr double alphas[] = {0.07, 0.08, 0.09, 0.10, 0.11, 0.12, 0.13, 0.15};
    const float size = panel.scale * 31.5F;
    const float drop = panel.scale * 3.5F;
    for (int32_t i = 0; i < count(alphas); i++) {
        const float grow = size * (1.0F - (static_cast<float>(i) / static_cast<float>(count(alphas))));
        shadowShape_.drawRound(panel.frame.grown(grow).moved(0.0F, drop), panel.radius + grow, 0, alphas[i]);
    }
    blurLayer_.mask().drawRound(panel.frame, panel.radius, white);
    art.layer.mask().clear();
    art.layer.mask().drawRound(panel.frame, panel.radius, white);
    sheet_.drawRound(panel.frame, panel.radius, colorOf(theme, ColoredPart::Background),
                     opacity(theme.backgroundOpacity));
}

/* All hints in the middle of a line. Returns how wide they are together. */
float MenuObjects::placeHints(const Box &line, const View &view, float size) {
    constexpr uint32_t actionColor = 0xD2D2D2;
    const float iconSize = size * 1.5F;
    const float iconGap = size * 0.35F;
    const float hintGap = size * 1.1F;
    const auto whole = static_cast<int32_t>(size);
    const uint32_t buttonColor = colorOf(view.theme, ColoredPart::RowText);
    const auto font = static_cast<TextFont>(view.theme.rowFont);
    float width = -hintGap;
    for (int32_t i = 0; i < view.hints.count; i++) {
        width += iconSize + iconGap + hints_[i].width + hintGap;
    }
    float x = line.x + ((line.width - width) * 0.5F);
    for (int32_t i = 0; i < view.hints.count; i++) {
        HintObjects &hint = hints_[i];
        const auto &[picture, button, action] = view.hints.list[i];
        const Box icon = {
            .x = x,
            .y = line.y + ((line.height - iconSize) * 0.5F),
            .width = iconSize,
            .height = iconSize,
        };
        const bool hasIcon = hint.icon.show(menu_, picture, icon);
        const TextSpan spans[] = {
            {.text = hasIcon ? "" : button, .size = whole, .color = buttonColor, .font = font},
            {.text = hasIcon ? "" : "  ", .size = whole, .color = buttonColor, .font = font},
            {.text = action, .size = whole, .color = actionColor, .font = font},
        };
        char html[htmlCapacity];
        TextWriter out(html);
        writeHtmlLine(out, Align::Left, spans);
        const float start = hasIcon ? iconSize + iconGap : 0.0F;
        const Box text = {.x = x + start, .y = line.y, .width = line.width, .height = line.height};
        hint.text.place(html, textLine(text, whole));
        hint.width = hint.text.textWidth();
        x += start + hint.width + hintGap;
    }
    return width;
}

/* One line in the footer, or on a strip of its own. That is as wide as the panel, or as the text at the bottom of the
 * screen. */
void MenuObjects::updateHints(const Panel &panel, const View &view) {
    constexpr float hintSize = 28.0F;
    constexpr float padding = 20.0F;
    for (int32_t i = view.hints.count; i < Hints::most; i++) {
        hints_[i].icon.hide();
        hints_[i].text.setVisible(false);
    }
    if (view.hints.count == 0) {
        return;
    }
    /* The first time finds out how wide the texts are. */
    const float room = panel.hints.width - (2.0F * panel.scale * padding);
    const float size = panel.scale * hintSize;
    placeHints(panel.hints, view, size);
    float width = placeHints(panel.hints, view, size);
    if (width > room) {
        placeHints(panel.hints, view, size * room / width);
        width = placeHints(panel.hints, view, size * room / width);
    }
    if (panel.hintsInside) {
        return;
    }
    Box strip = panel.hints;
    if (view.theme.hints == static_cast<int32_t>(HintPlace::ScreenBottom)) {
        strip.width = width + (2.0F * panel.scale * padding);
        strip.x += (panel.hints.width - strip.width) * 0.5F;
    }
    drawStrip(strip, panel, view.theme);
}

/* Behind a text that stands outside of the panel. */
void MenuObjects::drawStrip(const Box &box, const Panel &panel, const Theme &theme) const {
    constexpr double stripAlpha = 0.88; /* the white texts are read against a bright sky too */
    sheet_.drawRound(box, clamp(panel.radius, 0.0F, box.height * 0.5F), colorOf(theme, ColoredPart::Background),
                     stripAlpha);
}

/* The title bar of the categories, with the buttons that go through them at its ends. */
void MenuObjects::updateCategoryButtons(const Panel &panel, const Theme &theme) {
    const float size = panel.content * 46.0F;
    const float padding = panel.scale * paddingLeft;
    const Box &bar = panel.titleBar;
    const Box left = {
        .x = bar.x + padding,
        .y = bar.y + ((bar.height - size) * 0.5F),
        .width = size,
        .height = size,
    };
    const Box right = left.moved(bar.width - size - (2.0F * padding), 0.0F);
    const bool hasLeft = categoryButtons_[0].show(menu_, gfx::ButtonPicture::L1, left);
    const bool hasRight = categoryButtons_[1].show(menu_, gfx::ButtonPicture::R1, right);
    categoriesTitle_.place(panel, theme, hasLeft ? "" : "L1", "Categories", hasRight ? "" : "R1");
}

void MenuObjects::drawBar(const gfx::Shape &shape, const Box &box) const {
    gradient_.place(box);
    shape.drawRound(box, 0.0F, gradient_);
}

/* Along the top and the bottom of a bar. */
void MenuObjects::drawEdges(const gfx::Shape &shape, const Box &box, float thickness) const {
    Box edge = box;
    edge.height = thickness;
    drawBar(shape, edge);
    drawBar(shape, edge.moved(0.0F, box.height - thickness));
}

/* Beside the categories, the footer has the hints and the title bar has bright edges. */
void MenuObjects::drawPageEdges(const Panel &panel, const Theme &theme) const {
    constexpr double edgeAlpha = 0.8;
    useColors(theme, ColoredPart::TitleBarLeft, ColoredPart::TitleBarRight, opacity(theme.barOpacity) * 0.5);
    drawBar(art_.bars, panel.footer);
    useColors(theme, ColoredPart::TitleBarLeft, ColoredPart::TitleBarRight, edgeAlpha);
    drawEdges(art_.bars, panel.titleBar, panel.scale * edgeThickness);
}

void MenuObjects::drawBars(const gfx::Shape &shape, const Panel &panel, const Theme &theme,
                           List<const ViewRow> rows) const {
    constexpr double edgeAlpha = 0.6;
    const double alpha = opacity(theme.barOpacity);
    shape.clear();
    useColors(theme, ColoredPart::TitleBarLeft, ColoredPart::TitleBarRight, alpha);
    drawBar(shape, panel.titleBar);
    for (int32_t i = 0; i < rows.size(); i++) {
        if (!rows[i].selected) {
            continue;
        }
        const Box row = panel.row(i);
        useColors(theme, ColoredPart::SelectionLeft, ColoredPart::SelectionRight, alpha);
        drawBar(shape, row);
        useColors(theme, ColoredPart::SelectionLeft, ColoredPart::SelectionRight, edgeAlpha);
        drawEdges(shape, row, panel.scale * edgeThickness);
    }
}

void MenuObjects::updateCard(const Panel &panel, const View &view) const {
    cardLayer_.setVisible(view.card);
    cardTexts_[0].setVisible(view.card);
    cardTexts_[1].setVisible(view.card);
    if (!view.card) {
        return;
    }
    const Card card(view.theme, panel);
    cardLayer_.mask().clear();
    cardLayer_.mask().drawRound(card.frame, panel.radius, white);
    cardSheet_.clear();
    cardSheet_.drawRound(card.picture, 0.0F, colorOf(view.theme, ColoredPart::Background), backdropAlpha);
    useColors(view.theme, ColoredPart::TitleBarLeft, ColoredPart::TitleBarRight, opacity(view.theme.barOpacity));

    const char *selected = "";
    for (int32_t i = 0; i < view.rowCount; i++) {
        if (view.rows[i].selected) {
            selected = view.rows[i].label;
        }
    }
    const char *const texts[] = {selected, view.title};
    const Box boxes[] = {card.title, card.caption};
    const int32_t size = fontSize(panel, textSize);
    for (int32_t i = 0; i < count(texts); i++) {
        drawBar(cardSheet_, boxes[i]);
        cardTexts_[i].place(Html(Align::Center, titleSpan(view.theme, texts[i], size)).text(),
                            textLine(boxes[i], size));
    }
}

void updateRows(RowObjects (&objects)[mostRows], const RowPainter &painter, const RowStyle &style,
                List<const ViewRow> rows) {
    for (int32_t i = 0; i < mostRows; i++) {
        if (i >= rows.size()) {
            objects[i].hide();
        } else if (rows[i].section) {
            objects[i].updateHeading(painter, style, i, rows[i]);
        } else {
            objects[i].update(painter, style, i, rows[i]);
        }
    }
}

/* The panel with the first page. Its shapes for the rows join those of the menu. */
void MenuObjects::updateCategories(const Panel &page, const View &view, const RowStyle &style) {
    const List<const ViewRow> rows = {view.categories, view.categoryCount};
    const Panel panel = Panel::ofCategories(view.theme, page, rows.size());
    const bool isShown = rows.size() > 0;
    categoriesArt_.layer.setVisible(isShown);
    if (isShown) {
        drawPanel(panel, categoriesArt_, view.theme);
        showPart(categoriesArt_.header, filled(panel.header, 700.0F, 190.0F), view.theme.showsHeader);
        showPart(categoriesArt_.footer, filled(panel.footer, 700.0F, 65.0F), view.theme.showsFooter);
        drawBars(categoriesArt_.bars, panel, view.theme, rows);
        updateCategoryButtons(panel, view.theme);
    } else {
        categoriesTitle_.hide();
        categoryButtons_[0].hide();
        categoryButtons_[1].hide();
    }
    useColors(view.theme, ColoredPart::ControlsLeft, ColoredPart::ControlsRight, 1.0);
    const RowPainter painter(panel, marks_, gradient_, {.accent = style.value, .arrows = style.value});
    RowStyle quiet = style;
    quiet.value = noteColor;
    updateRows(categories_, painter, quiet, rows);
}

void MenuObjects::updateMenu(const View &view) {
    const Theme &theme = view.theme;
    const List<const ViewRow> rows = {view.rows, view.rowCount};
    const Panel panel(theme, rows.size());
    const RowStyle style = {
        .heading = colorOf(theme, ColoredPart::HeadingText),
        .label = colorOf(theme, ColoredPart::RowText),
        .value = colorOf(theme, ColoredPart::ValueText),
        .font = static_cast<TextFont>(theme.rowFont),
    };
    const bool hasCategories = view.categoryCount > 0;
    clearPanels();
    marks_.clear();
    updateCategories(panel, view, style);

    drawPanel(panel, art_, theme);
    drawBars(art_.bars, panel, theme, rows);
    showPart(art_.header, panel.header, theme.showsHeader && !hasCategories);
    showPart(art_.footer, panel.footer, theme.showsFooter && !panel.hintsInside && panel.footer.height > 0.0F);
    if (hasCategories) {
        drawPageEdges(panel, theme);
    }
    title_.place(panel, theme, hasCategories ? "" : view.version, view.title, view.position);
    updateHints(panel, view);
    const Box explained = explanation_.show(view.explanation, panel, theme);
    if (explained.height > 0.0F) {
        drawStrip(explained, panel, theme);
    }
    updateCard(panel, view);

    useColors(theme, ColoredPart::ControlsLeft, ColoredPart::ControlsRight, 1.0);
    const RowPainter painter(panel, marks_, gradient_,
                             {.accent = colorOf(theme, ColoredPart::ControlsLeft), .arrows = style.value});
    if (theme.showsScrollbar) {
        painter.drawScrollbar(view.scroll, view.total);
    }
    updateRows(rows_, painter, style, rows);
    menu_.setVisible(true);
}

void MenuObjects::updateOverlay(const Overlay &overlay) {
    for (int32_t i = 0; i < overlay.count; i++) {
        const auto &[box, html] = overlay.lines[i];
        overlay_[i].place(html, {.x = box.x, .y = box.y, .width = box.width, .height = box.height});
    }
    for (int32_t i = overlay.count; i < overlayUsed_; i++) {
        overlay_[i].setVisible(false);
    }
    if (overlayUsed_ < overlay.count) {
        overlayUsed_ = overlay.count;
    }
}

/* Phone screen UI, in the phone movie's 512 x 1024 stage. */
void appendEscaped(TextWriter &out, const char *text, size_t limit) {
    size_t i = 0;
    for (; text[i] && i < limit; i++) {
        const char c = text[i];
        if (c == '&') {
            out.append("&amp;");
        } else if (c == '<') {
            out.append("&lt;");
        } else if (c == '>') {
            out.append("&gt;");
        } else if (c == '"') {
            out.append("&quot;");
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out.append(c);
        }
    }
    if (text[i]) {
        out.append("...");
    }
}

void placePhoneText(const gfx::Text &text, const Box &box, const char *font, int32_t size, const char *color,
                    const char *body, bool bold, const char *align) {
    char html[640];
    TextWriter out(html);
    out.append("<p align=\"", align, "\"><font face=\"", font, "\" size=\"", size, "\" color=\"#", color, "\">");
    if (bold) {
        out.append("<b>");
    }
    appendEscaped(out, body, 120);
    if (bold) {
        out.append("</b>");
    }
    out.append("</font></p>");
    text.place(html, box, true);
}

void drawTriangle(gfx::Shape &shape, float ax, float ay, float bx, float by, float cx, float cy, uint32_t color,
                  double alpha = 1.0) {
    const float points[] = {ax, ay, bx, by, cx, cy};
    shape.drawPolygon(points, 3, color, alpha);
}

void drawSegment(gfx::Shape &shape, float x1, float y1, float x2, float y2, float thickness, uint32_t color,
                 double alpha = 1.0) {
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float length = __builtin_sqrtf((dx * dx) + (dy * dy));
    if (length <= 0.0F) {
        return;
    }
    const float half = thickness * 0.5F;
    const float nx = (-dy / length) * half;
    const float ny = (dx / length) * half;
    const float points[] = {x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny};
    shape.drawPolygon(points, 4, color, alpha);
}

/* The three curved bands of the Spotify mark, normalized to the icon's diameter. */
constexpr float spotifyBand1[] = {
    -0.343F, -0.167F, -0.337F, -0.181F, -0.312F, -0.200F, -0.222F, -0.220F, -0.124F, -0.229F, 0.028F,  -0.226F,
    0.142F,  -0.208F, 0.249F,  -0.177F, 0.343F,  -0.132F, 0.356F,  -0.120F, 0.364F,  -0.103F, 0.364F,  -0.079F,
    0.349F,  -0.058F, 0.329F,  -0.050F, 0.312F,  -0.050F, 0.220F,  -0.093F, 0.159F,  -0.112F, 0.065F,  -0.132F,
    -0.007F, -0.140F, -0.104F, -0.142F, -0.181F, -0.136F, -0.286F, -0.112F, -0.310F, -0.112F, -0.323F, -0.118F,
    -0.343F, -0.146F,
};
constexpr int32_t spotifyBand1Count = 25;
constexpr float spotifyBand2[] = {
    -0.308F, -0.005F, -0.302F, -0.019F, -0.288F, -0.030F, -0.196F, -0.052F, -0.122F, -0.060F, 0.001F,  -0.056F,
    0.093F,  -0.040F, 0.177F,  -0.015F, 0.278F,  0.034F,  0.288F,  0.042F,  0.296F,  0.060F,  0.296F,  0.069F,
    0.280F,  0.095F,  0.265F,  0.103F,  0.249F,  0.103F,  0.140F,  0.050F,  0.021F,  0.021F,  -0.063F, 0.013F,
    -0.138F, 0.015F,  -0.280F, 0.040F,  -0.296F, 0.032F,  -0.308F, 0.013F,
};
constexpr int32_t spotifyBand2Count = 22;
constexpr float spotifyBand3[] = {
    -0.290F, 0.147F, -0.269F, 0.126F, -0.187F, 0.110F, -0.130F, 0.104F, -0.005F, 0.106F, 0.073F,  0.120F, 0.146F,
    0.144F,  0.222F, 0.183F, 0.233F,  0.200F, 0.233F,  0.212F, 0.224F,  0.229F, 0.200F,  0.237F, 0.114F, 0.194F,
    0.021F,  0.169F, -0.028F, 0.163F, -0.122F, 0.163F, -0.269F, 0.185F, -0.284F, 0.173F, -0.290F, 0.161F,
};
constexpr int32_t spotifyBand3Count = 19;

void drawSpotifyLogo(gfx::Shape &shape, float cx, float cy, float diameter, uint32_t color) {
    const auto drawBand = [&](const float *points, int32_t count) {
        float scaled[64];
        for (int32_t i = 0; i < count; i++) {
            scaled[i * 2] = cx + (points[i * 2] * diameter);
            scaled[i * 2 + 1] = cy + (points[i * 2 + 1] * diameter);
        }
        shape.drawPolygon(scaled, count, color, 1.0);
    };
    drawBand(spotifyBand1, spotifyBand1Count);
    drawBand(spotifyBand2, spotifyBand2Count);
    drawBand(spotifyBand3, spotifyBand3Count);
}

void drawPrevious(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    shape.drawRound({.x = cx - 17.0F, .y = cy - 14.0F, .width = 4.5F, .height = 28.0F}, 2.0F, color, 1.0);
    drawTriangle(shape, cx - 9.0F, cy, cx + 14.0F, cy - 15.0F, cx + 14.0F, cy + 15.0F, color);
}

void drawNext(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    drawTriangle(shape, cx + 9.0F, cy, cx - 14.0F, cy - 15.0F, cx - 14.0F, cy + 15.0F, color);
    shape.drawRound({.x = cx + 12.5F, .y = cy - 14.0F, .width = 4.5F, .height = 28.0F}, 2.0F, color, 1.0);
}

void drawShuffle(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    drawSegment(shape, cx - 16.0F, cy - 8.0F, cx - 8.0F, cy - 8.0F, 3.0F, color);
    drawSegment(shape, cx - 8.0F, cy - 8.0F, cx + 8.0F, cy + 8.0F, 3.0F, color);
    drawSegment(shape, cx + 8.0F, cy + 8.0F, cx + 13.0F, cy + 8.0F, 3.0F, color);
    drawTriangle(shape, cx + 18.0F, cy + 8.0F, cx + 11.0F, cy + 2.5F, cx + 11.0F, cy + 13.5F, color);
    drawSegment(shape, cx - 16.0F, cy + 8.0F, cx - 8.0F, cy + 8.0F, 3.0F, color);
    drawSegment(shape, cx - 8.0F, cy + 8.0F, cx + 8.0F, cy - 8.0F, 3.0F, color);
    drawSegment(shape, cx + 8.0F, cy - 8.0F, cx + 13.0F, cy - 8.0F, 3.0F, color);
    drawTriangle(shape, cx + 18.0F, cy - 8.0F, cx + 11.0F, cy - 13.5F, cx + 11.0F, cy - 2.5F, color);
}

void drawRepeat(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    constexpr float degree = 3.14159265F / 180.0F;
    shape.drawRingPart({.x = cx, .y = cy, .inner = 9.0F, .outer = 12.0F, .from = -80.0F * degree,
                        .to = 80.0F * degree, .gap = 0.0F},
                       color, 1.0);
    shape.drawRingPart({.x = cx, .y = cy, .inner = 9.0F, .outer = 12.0F, .from = 100.0F * degree,
                        .to = 260.0F * degree, .gap = 0.0F},
                       color, 1.0);
    drawTriangle(shape, cx + 10.5F, cy + 6.0F, cx + 5.0F, cy - 2.0F, cx + 16.0F, cy - 2.0F, color);
    drawTriangle(shape, cx - 10.5F, cy - 6.0F, cx - 5.0F, cy + 2.0F, cx - 16.0F, cy + 2.0F, color);
}

void drawHomeIcon(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    drawTriangle(shape, cx, cy - 14.0F, cx - 15.0F, cy - 1.0F, cx + 15.0F, cy - 1.0F, color);
    shape.drawRound({.x = cx - 10.0F, .y = cy - 2.0F, .width = 20.0F, .height = 15.0F}, 2.5F, color, 1.0);
}

void drawSearchIcon(gfx::Shape &shape, float cx, float cy, uint32_t ringColor, uint32_t background) {
    shape.drawEllipse({.x = cx - 12.0F, .y = cy - 12.0F, .width = 20.0F, .height = 20.0F}, ringColor, 1.0);
    shape.drawEllipse({.x = cx - 8.0F, .y = cy - 8.0F, .width = 12.0F, .height = 12.0F}, background, 1.0);
    drawSegment(shape, cx + 4.0F, cy + 4.0F, cx + 12.0F, cy + 12.0F, 3.0F, ringColor);
}

void drawLibraryIcon(gfx::Shape &shape, float cx, float cy, uint32_t color) {
    shape.drawRound({.x = cx - 13.0F, .y = cy - 10.0F, .width = 4.0F, .height = 22.0F}, 2.0F, color, 1.0);
    shape.drawRound({.x = cx - 6.0F, .y = cy - 14.0F, .width = 4.0F, .height = 26.0F}, 2.0F, color, 1.0);
    shape.drawRound({.x = cx + 1.0F, .y = cy - 8.0F, .width = 4.0F, .height = 20.0F}, 2.0F, color, 1.0);
    shape.drawRound({.x = cx + 8.0F, .y = cy - 11.0F, .width = 4.0F, .height = 23.0F}, 2.0F, color, 1.0);
}

void drawEllipseRing(gfx::Shape &shape, float cx, float cy, float rx, float ry, float thickness, uint32_t color,
                     double alpha = 1.0) {
    if (rx <= 0.0F || ry <= 0.0F || thickness <= 0.0F) {
        return;
    }
    const float innerX = rx - thickness;
    const float innerY = ry - thickness;
    if (innerX <= 0.0F || innerY <= 0.0F) {
        shape.drawEllipse({.x = cx - rx, .y = cy - ry, .width = rx * 2.0F, .height = ry * 2.0F}, color, alpha);
        return;
    }
    constexpr int32_t points = 48;
    /* Unit circle, to avoid a runtime dependency on libm in the freestanding core. */
    static constexpr float circle[points * 2] = {
    1.000000F, 0.000000F, 0.991445F, 0.130526F, 0.965926F, 0.258819F, 0.923880F, 0.382683F,
    0.866025F, 0.500000F, 0.793353F, 0.608761F, 0.707107F, 0.707107F, 0.608761F, 0.793353F,
    0.500000F, 0.866025F, 0.382683F, 0.923880F, 0.258819F, 0.965926F, 0.130526F, 0.991445F,
    0.000000F, 1.000000F, -0.130526F, 0.991445F, -0.258819F, 0.965926F, -0.382683F, 0.923880F,
    -0.500000F, 0.866025F, -0.608761F, 0.793353F, -0.707107F, 0.707107F, -0.793353F, 0.608761F,
    -0.866025F, 0.500000F, -0.923880F, 0.382683F, -0.965926F, 0.258819F, -0.991445F, 0.130526F,
    -1.000000F, 0.000000F, -0.991445F, -0.130526F, -0.965926F, -0.258819F, -0.923880F, -0.382683F,
    -0.866025F, -0.500000F, -0.793353F, -0.608761F, -0.707107F, -0.707107F, -0.608761F, -0.793353F,
    -0.500000F, -0.866025F, -0.382683F, -0.923880F, -0.258819F, -0.965926F, -0.130526F, -0.991445F,
    -0.000000F, -1.000000F, 0.130526F, -0.991445F, 0.258819F, -0.965926F, 0.382683F, -0.923880F,
    0.500000F, -0.866025F, 0.608761F, -0.793353F, 0.707107F, -0.707107F, 0.793353F, -0.608761F,
    0.866025F, -0.500000F, 0.923880F, -0.382683F, 0.965926F, -0.258819F, 0.991445F, -0.130526F
    };
    for (int32_t i = 0; i < points; i++) {
        const int32_t i1 = (i + 2) % points; /* half a step of overlap hides AA seams */
        const float c0 = circle[i * 2], s0 = circle[i * 2 + 1];
        const float c1 = circle[i1 * 2], s1 = circle[i1 * 2 + 1];
        const float quad[] = {
            cx + (c0 * rx),      cy + (s0 * ry),      cx + (c1 * rx),      cy + (s1 * ry),
            cx + (c1 * innerX),  cy + (s1 * innerY),  cx + (c0 * innerX),  cy + (s0 * innerY),
        };
        shape.drawPolygon(quad, 4, color, alpha);
    }
}

void drawDeviceIcon(gfx::Shape &shape, float cx, float cy, uint32_t color, uint32_t hole) {
    shape.drawRound({.x = cx - 6.0F, .y = cy - 10.0F, .width = 12.0F, .height = 20.0F}, 3.0F, color, 1.0);
    shape.drawRound({.x = cx - 3.5F, .y = cy - 6.5F, .width = 7.0F, .height = 4.0F}, 1.5F, hole, 1.0);
    shape.drawEllipse({.x = cx - 2.0F, .y = cy + 2.0F, .width = 4.0F, .height = 4.0F}, hole, 1.0);
}

void formatPhoneTime(char (&out)[16], uint32_t milliseconds) {
    const uint32_t seconds = milliseconds / 1000;
    TextWriter writer(out);
    writer.append(seconds / 60, seconds % 60 < 10 ? ":0" : ":", seconds % 60);
}

class PhoneObjects {
  public:
    bool prepare() {
        constexpr uint32_t mostTries = 20;
        constexpr uint32_t retryFrames = 60;
        if (ready_) {
            return true;
        }
        const uint32_t failures = failures_;
        const bool tooEarly = failures > 0 && static_cast<int32_t>(frameNumber() - retryAt_) < 0;
        if (failures >= mostTries || tooEarly) {
            return false;
        }
        ready_ = build();
        if (ready_) {
            log("[ol] gfx phone ui ready");
            return true;
        }
        forget();
        failures_ = failures + 1;
        retryAt_ = frameNumber() + retryFrames;
        return false;
    }

    void forget() { __builtin_memset(static_cast<void *>(this), 0, sizeof *this); }

    uint64_t rootValue() const { return root_.rawValue(); }

    void hideAll() const {
        appCanvas_.setVisible(false);
        tileCanvas_.setVisible(false);
        cover_.hide();
        coverLayer_.setVisible(false);
        coverLayer_.mask().setVisible(false);
        appBrand_.setVisible(false);
        appStatus_.setVisible(false);
        appTitle_.setVisible(false);
        appArtist_.setVisible(false);
        appSub_.setVisible(false);
        appElapsed_.setVisible(false);
        appDuration_.setVisible(false);
        appHint_.setVisible(false);
        pageTitle_.setVisible(false);
        searchQuery_.setVisible(false);
        searchSection_.setVisible(false);
        searchEmptyTitle_.setVisible(false);
        searchEmptySub_.setVisible(false);
        navHome_.setVisible(false);
        navSearch_.setVisible(false);
        navLibrary_.setVisible(false);
        tileLabel_.setVisible(false);
        for (int32_t i = 0; i < 5; i++) {
            resultTitle_[i].setVisible(false);
            resultSub_[i].setVisible(false);
            resultImage_[i].hide();
        }
        for (int32_t i = 0; i < 6; i++) {
            cardTitle_[i].setVisible(false);
            cardSub_[i].setVisible(false);
            cardImage_[i].hide();
            cardLayer_[i].setVisible(false);
            cardLayer_[i].mask().setVisible(false);
            detailNum_[i].setVisible(false);
            detailTitle_[i].setVisible(false);
            detailSub_[i].setVisible(false);
        }
        detailSubtitle_.setVisible(false);
        detailImage_.hide();
        detailLayer_.setVisible(false);
        detailLayer_.mask().setVisible(false);
    }

    void drawApp(const PhoneView &phone) {
        hideAll();
        const int32_t page = phoneAppPage();
        static PhoneLibrary library;
        if (!readPhoneLibrary(library)) {
            library = PhoneLibrary{};
        }
        if (page == 1) {
            drawSearch(phone, library);
        } else if (page == 2) {
            drawLibrary(phone, library);
        } else if (page == 3) {
            drawDetail(phone, library);
        } else {
            drawHome(phone, library);
        }
    }

    void drawTile(bool newsSelected, const float box[4]) {
        hideAll();
        float x = box[0];
        float y = box[1];
        float w = box[2];
        float h = box[3];
        if (!(w > 20.0F && h > 20.0F && w < 300.0F && h < 300.0F)) {
            x = 161.2F;
            y = 560.0F;
            w = 85.3F;
            h = 96.0F;
        }
        tileCanvas_.setVisible(true);
        tileCanvas_.clear();
        const float cx = x + (w * 0.5F);
        const float cy = y + (h * 0.5F);
        if (newsSelected) {
            const float thickness = (w < h ? w : h) * 0.03F;
            drawEllipseRing(tileCanvas_, cx, cy, w * 0.49F, h * 0.49F, thickness, 0xF5F5F7, 1.0);
        }
        const float insetX = w * 0.07F;
        const float insetY = h * 0.07F;
        const float circleW = w - (2.0F * insetX);
        const float circleH = h - (2.0F * insetY);
        tileCanvas_.drawEllipse({.x = x + insetX, .y = y + insetY, .width = circleW, .height = circleH}, 0x1ED760,
                                1.0);
        drawSpotifyLogo(tileCanvas_, cx, cy, (circleW < circleH ? circleW : circleH), 0x000000);
        static_cast<void>(root_.addChild(tileCanvas_));
        if (newsSelected) {
            constexpr float pillX = 178.0F;
            constexpr float pillY = 864.0F;
            constexpr float pillW = 156.0F / 0.85F;
            constexpr float pillH = 46.0F;
            placePhoneText(tileLabel_, {.x = pillX, .y = pillY, .width = pillW, .height = pillH}, "$font15", 30,
                           "FFFFFF", "Spotify", false, "center");
            static_cast<void>(root_.addChild(tileLabel_));
        }
    }

  private:
    static constexpr uint32_t green = 0x1ED760;
    static constexpr uint32_t surface = 0x17211B;
    static constexpr uint32_t border = 0x2A3A31;
    static constexpr uint32_t muted = 0x8D9892;
    static constexpr uint32_t textGray = 0xB3B3B3;

    struct Status {
        const char *label;
        uint32_t dot;
    };

    static Status statusOf(const PhoneView &phone) {
        if (!phone.connected) {
            return {"Connecting", muted};
        }
        if (!phone.loggedIn) {
            return {"Signed out", muted};
        }
        if (!phone.active) {
            return {"Inactive", muted};
        }
        if (phone.status == 1) {
            return {"Playing", green};
        }
        if (phone.status == 2) {
            return {"Paused", textGray};
        }
        return {"Ready", muted};
    }

    void drawBackground() const {
        appCanvas_.setVisible(true);
        appCanvas_.clear();
        const Accent background = {.left = 0x111B16, .right = 0x080C0A};
        appBackground_.setColors(background, 1.0);
        appBackground_.place({.x = 0.0F, .y = 0.0F, .width = 512.0F, .height = 1024.0F}, 1.5707963F);
        appCanvas_.drawRound({.x = 0.0F, .y = 0.0F, .width = 512.0F, .height = 1024.0F}, 0.0F, appBackground_);
        appCanvas_.drawEllipse({.x = 90.0F, .y = -170.0F, .width = 500.0F, .height = 380.0F}, green, 0.075);
        appCanvas_.drawEllipse({.x = -160.0F, .y = 620.0F, .width = 380.0F, .height = 380.0F}, green, 0.035);
    }

    void drawTopBar(const PhoneView &phone) {
        appCanvas_.drawEllipse({.x = 36.0F, .y = 24.0F, .width = 34.0F, .height = 34.0F}, green, 1.0);
        drawSpotifyLogo(appCanvas_, 53.0F, 41.0F, 34.0F, 0x000000);
        appCanvas_.drawRound({.x = 350.0F, .y = 24.0F, .width = 124.0F, .height = 34.0F}, 17.0F, border, 1.0);
        appCanvas_.drawRound({.x = 351.2F, .y = 25.2F, .width = 121.6F, .height = 31.6F}, 15.8F, surface, 1.0);
        const Status status = statusOf(phone);
        appCanvas_.drawEllipse({.x = 365.0F, .y = 36.0F, .width = 9.0F, .height = 9.0F}, status.dot, 1.0);
        placePhoneText(appBrand_, {.x = 78.0F, .y = 22.0F, .width = 220.0F, .height = 44.0F}, "$font14", 28, "FFFFFF",
                       "Spotify", true, "left");
        placePhoneText(appStatus_, {.x = 380.0F, .y = 26.0F, .width = 88.0F, .height = 30.0F}, "$font15", 13,
                       "D8DFDB", status.label, false, "left");
    }

    void drawBottomNav(int32_t page, int32_t row, int32_t index) {
        appCanvas_.drawRound({.x = 0.0F, .y = 942.0F, .width = 512.0F, .height = 82.0F}, 0.0F, 0x0A0F0D, 1.0);
        appCanvas_.drawRound({.x = 0.0F, .y = 941.0F, .width = 512.0F, .height = 1.2F}, 0.0F, 0x26332D, 1.0);
        const float centers[3] = {96.0F, 256.0F, 416.0F};
        const float cx = centers[page < 0 || page > 2 ? 0 : page];
        if (row == 2) {
            appCanvas_.drawRound({.x = cx - 32.0F, .y = 947.0F, .width = 64.0F, .height = 42.0F}, 21.0F, 0x2E4639, 1.0);
            appCanvas_.drawRound({.x = cx - 30.0F, .y = 949.0F, .width = 60.0F, .height = 38.0F}, 19.0F, 0x17271F, 1.0);
        } else {
            appCanvas_.drawRound({.x = cx - 24.0F, .y = 951.0F, .width = 48.0F, .height = 34.0F}, 17.0F, 0x17271F, 1.0);
        }
        drawHomeIcon(appCanvas_, 96.0F, 968.0F, page == 0 ? 0xFFFFFF : 0xAAB3AE);
        drawSearchIcon(appCanvas_, 256.0F, 968.0F, page == 1 ? 0xFFFFFF : 0xAAB3AE, page == 1 ? 0x17271F : 0x0A0F0D);
        drawLibraryIcon(appCanvas_, 416.0F, 968.0F, page == 2 ? 0xFFFFFF : 0xAAB3AE);
        placePhoneText(navHome_, {.x = 36.0F, .y = 991.0F, .width = 120.0F, .height = 24.0F}, "$font15", 13,
                       page == 0 ? "FFFFFF" : "8F9893", "Home", page == 0, "center");
        placePhoneText(navSearch_, {.x = 196.0F, .y = 991.0F, .width = 120.0F, .height = 24.0F}, "$font15", 12,
                       page == 1 ? "FFFFFF" : "8F9893", "Search", page == 1, "center");
        placePhoneText(navLibrary_, {.x = 336.0F, .y = 991.0F, .width = 160.0F, .height = 24.0F}, "$font15", 12,
                       page == 2 ? "FFFFFF" : "8F9893", "Your Library", page == 2, "center");
        (void)index;
    }

    void addNavAndChrome() const {
        static_cast<void>(root_.addChild(appBrand_));
        static_cast<void>(root_.addChild(appStatus_));
        static_cast<void>(root_.addChild(appHint_));
        static_cast<void>(root_.addChild(navHome_));
        static_cast<void>(root_.addChild(navSearch_));
        static_cast<void>(root_.addChild(navLibrary_));
    }

    void drawHome(const PhoneView &phone, const PhoneLibrary &library) {
        (void)library;
        const int32_t row = phoneFocusRow();
        const int32_t focusIndex = phoneFocusIndex();
        const int32_t index = focusIndex < 0 ? 0 : (focusIndex > 4 ? 4 : focusIndex);
        const int32_t page = 0;
        drawBackground();
        drawTopBar(phone);

        /* Album artwork, full-width like the phone app; the masked cover sits on top. */
        appCanvas_.drawRound({.x = 42.0F, .y = 106.0F, .width = 432.0F, .height = 424.0F}, 16.0F, 0x000000, 0.32F);
        appCanvas_.drawRound({.x = 40.0F, .y = 96.0F, .width = 432.0F, .height = 432.0F}, 12.0F, 0x131D18, 1.0);
        appCanvas_.drawEllipse({.x = 188.0F, .y = 244.0F, .width = 136.0F, .height = 136.0F}, green, 1.0);
        drawSpotifyLogo(appCanvas_, 256.0F, 312.0F, 136.0F, 0x000000);

        const uint32_t duration = phone.durationMs;
        const uint32_t position = duration > 0 && phone.positionMs > duration ? duration : phone.positionMs;
        const float totalSeconds = duration > 0 ? static_cast<float>(position) / static_cast<float>(duration) : 0.0F;
        if (row == 1) {
            appCanvas_.drawRound({.x = 26.0F, .y = 632.0F, .width = 460.0F, .height = 30.0F}, 15.0F, border, 1.0);
            appCanvas_.drawRound({.x = 27.4F, .y = 633.4F, .width = 457.2F, .height = 27.2F}, 13.6F, surface, 1.0);
        }
        const float barY = 644.0F;
        const float barH = row == 1 ? 6.0F : 4.0F;
        const float barMid = barY + (barH * 0.5F);
        appCanvas_.drawRound({.x = 40.0F, .y = barY, .width = 432.0F, .height = barH}, barH * 0.5F, 0x3C4641, 1.0);
        const float played = 432.0F * totalSeconds;
        if (totalSeconds > 0.0F) {
            appCanvas_.drawRound({.x = 40.0F, .y = barY, .width = played > 2.0F ? played : 2.0F, .height = barH},
                                 barH * 0.5F, 0xFFFFFF, 1.0);
        }
        const float knobX = 40.0F + played;
        if (row == 1) {
            appCanvas_.drawEllipse({.x = knobX - 9.0F, .y = barMid - 9.0F, .width = 18.0F, .height = 18.0F}, green,
                                   1.0);
            appCanvas_.drawEllipse({.x = knobX - 5.5F, .y = barMid - 5.5F, .width = 11.0F, .height = 11.0F},
                                   0xFFFFFF, 1.0);
        } else if (totalSeconds > 0.0F) {
            appCanvas_.drawEllipse({.x = knobX - 5.0F, .y = barMid - 5.0F, .width = 10.0F, .height = 10.0F},
                                   0xFFFFFF, 1.0);
        }

        const float controlY = 746.0F;
        const float sideX[4] = {56.0F, 148.0F, 364.0F, 454.0F};
        const int32_t sideItem[4] = {0, 1, 3, 4};
        for (int32_t i = 0; i < 4; i++) {
            if (row == 0 && index == sideItem[i]) {
                appCanvas_.drawEllipse({.x = sideX[i] - 26.0F, .y = controlY - 26.0F, .width = 52.0F,
                                        .height = 52.0F},
                                       green, 0.16);
                drawEllipseRing(appCanvas_, sideX[i], controlY, 26.0F, 26.0F, 1.8F, green, 1.0);
            }
        }
        const bool playFocused = row == 0 && index == 2;
        if (playFocused) {
            drawEllipseRing(appCanvas_, 256.0F, controlY, 46.0F, 46.0F, 3.2F, green, 1.0);
        } else {
            appCanvas_.drawEllipse({.x = 212.0F, .y = controlY - 44.0F, .width = 88.0F, .height = 88.0F}, green, 0.09);
        }
        const uint32_t shuffleColor = phone.shuffle != 0 ? green : 0xFFFFFF;
        const uint32_t repeatColor = phone.repeat != 0 ? green : 0xFFFFFF;
        drawShuffle(appCanvas_, sideX[0], controlY, shuffleColor);
        drawPrevious(appCanvas_, sideX[1], controlY, 0xFFFFFF);
        appCanvas_.drawEllipse({.x = 218.0F, .y = controlY - 38.0F, .width = 76.0F, .height = 76.0F}, 0xFFFFFF, 1.0);
        if (phone.status == 1) {
            appCanvas_.drawRound({.x = 242.5F, .y = controlY - 15.0F, .width = 8.0F, .height = 30.0F}, 2.5F,
                                 0x0B100D, 1.0);
            appCanvas_.drawRound({.x = 261.5F, .y = controlY - 15.0F, .width = 8.0F, .height = 30.0F}, 2.5F,
                                 0x0B100D, 1.0);
        } else {
            drawTriangle(appCanvas_, 248.0F, controlY - 15.0F, 248.0F, controlY + 15.0F, 273.0F, controlY,
                         0x0B100D);
        }
        drawNext(appCanvas_, sideX[2], controlY, 0xFFFFFF);
        drawRepeat(appCanvas_, sideX[3], controlY, repeatColor);

        char sub[160];
        TextWriter subOut(sub);
        const char *device = phone.device[0] ? phone.device : "Grand Theft Auto 6";
        const bool activeDevice = phone.connected && phone.loggedIn && phone.active;
        if (phone.message[0]) {
            subOut.append(phone.message);
        } else if (!phone.connected) {
            subOut.append("Connecting to Soloist...");
        } else if (!phone.loggedIn) {
            subOut.append("Spotify signed out");
        } else if (!phone.active) {
            subOut.append("Connect from the Spotify app");
        } else if (phone.status == 1) {
            subOut.append("Playing on ", device);
        } else if (phone.status == 2) {
            subOut.append("Paused on ", device);
        } else {
            subOut.append("Ready on ", device);
        }
        const uint32_t deviceColor = activeDevice ? green : muted;
        drawDeviceIcon(appCanvas_, 49.0F, 850.0F, deviceColor, 0x0C130F);

        char elapsed[16];
        char total[16];
        formatPhoneTime(elapsed, position);
        formatPhoneTime(total, duration);
        const char *title = phone.title[0] ? phone.title : "Nothing playing";
        const char *artist = phone.artist[0] ? phone.artist : (phone.title[0] ? "" : "Open Spotify and pick a song");
        const char *hint = row == 1 ? "Left / Right  Seek     Down  Transport     Circle  Back"
                                    : (row == 2 ? "Left / Right  Tab     Cross  Open     Circle  Back"
                                                : "D-pad Move   Cross Select   Triangle Play   Down  Nav");
        size_t titleLength = 0;
        while (title[titleLength] && titleLength < 80) {
            titleLength++;
        }
        const int32_t titleSize = titleLength <= 18 ? 30 : (titleLength <= 26 ? 26 : (titleLength <= 34 ? 23 : 20));
        placePhoneText(appTitle_, {.x = 40.0F, .y = 544.0F, .width = 432.0F, .height = 40.0F}, "$font14", titleSize,
                       "FFFFFF", title, true, "left");
        placePhoneText(appArtist_, {.x = 40.0F, .y = 586.0F, .width = 432.0F, .height = 28.0F}, "$font15", 18,
                       "B3B3B3", artist, false, "left");
        placePhoneText(appSub_, {.x = 64.0F, .y = 838.0F, .width = 408.0F, .height = 28.0F}, "$font15", 14,
                       activeDevice ? "1ED760" : "9AA49E", sub, false, "left");
        placePhoneText(appElapsed_, {.x = 40.0F, .y = 662.0F, .width = 150.0F, .height = 22.0F}, "$font15", 11,
                       "99A49E", elapsed, false, "left");
        placePhoneText(appDuration_, {.x = 322.0F, .y = 662.0F, .width = 150.0F, .height = 22.0F}, "$font15", 11,
                       "99A49E", total, false, "right");
        placePhoneText(appHint_, {.x = 10.0F, .y = 896.0F, .width = 492.0F, .height = 26.0F}, "$font15", 10,
                       "7C8882", hint, false, "center");
        drawBottomNav(page, row, focusIndex);

        const uint32_t coverKey = phoneCoverKey();
        bool coverLoaded = false;
        if (coverKey != 0) {
            cover_.show(urls::cover, coverKey);
            cover_.poll();
            if (cover_.isLoaded()) {
                coverLayer_.mask().clear();
                coverLayer_.mask().drawRound({.x = 40.0F, .y = 96.0F, .width = 432.0F, .height = 432.0F}, 12.0F,
                                             0xFFFFFF, 1.0);
                coverLayer_.mask().setVisible(true);
                coverLayer_.setVisible(true);
                cover_.place({.x = 40.0F, .y = 96.0F, .width = 432.0F, .height = 432.0F});
                coverLoaded = true;
            } else {
                cover_.hide();
                coverLayer_.setVisible(false);
                coverLayer_.mask().setVisible(false);
            }
        }
        static_cast<void>(root_.addChild(appCanvas_));
        if (coverLoaded) {
            static_cast<void>(root_.addChild(coverLayer_.mask()));
            static_cast<void>(root_.addChild(coverLayer_));
        }
        static_cast<void>(root_.addChild(appTitle_));
        static_cast<void>(root_.addChild(appArtist_));
        static_cast<void>(root_.addChild(appSub_));
        static_cast<void>(root_.addChild(appElapsed_));
        static_cast<void>(root_.addChild(appDuration_));
        addNavAndChrome();
    }

    void drawSearch(const PhoneView &phone, const PhoneLibrary &library) {
        const int32_t row = phoneFocusRow();
        int32_t index = phoneFocusIndex();
        const int32_t page = 1;
        drawBackground();
        drawTopBar(phone);
        placePhoneText(pageTitle_, {.x = 40.0F, .y = 94.0F, .width = 432.0F, .height = 44.0F}, "$font14", 30,
                       "FFFFFF", "Search", true, "left");

        /* Search field. */
        const bool searchFocused = row == 0;
        if (searchFocused) {
            appCanvas_.drawRound({.x = 38.0F, .y = 144.0F, .width = 436.0F, .height = 58.0F}, 29.0F, green, 1.0);
            appCanvas_.drawRound({.x = 40.0F, .y = 146.0F, .width = 432.0F, .height = 54.0F}, 27.0F, surface, 1.0);
        } else {
            appCanvas_.drawRound({.x = 39.0F, .y = 145.0F, .width = 434.0F, .height = 56.0F}, 28.0F, border, 1.0);
            appCanvas_.drawRound({.x = 40.0F, .y = 146.0F, .width = 432.0F, .height = 54.0F}, 27.0F, surface, 1.0);
        }
        drawSearchIcon(appCanvas_, 68.0F, 173.0F, searchFocused ? 0xFFFFFF : 0x9AA49E, surface);
        placePhoneText(searchQuery_, {.x = 92.0F, .y = 160.0F, .width = 360.0F, .height = 30.0F}, "$font15", 17,
                       library.query[0] ? "FFFFFF" : "8F9893",
                       library.query[0] ? library.query : "Artists, songs, albums...", false, "left");

        const bool hasQuery = library.query[0] != '\0';
        const int32_t listCount = hasQuery ? static_cast<int32_t>(library.resultCount)
                                          : static_cast<int32_t>(library.recentCount);
        bool resultLoaded[5] = {};
        if (index < 0) {
            index = 0;
        }
        if (index > 0 && index >= listCount) {
            index = listCount > 0 ? listCount - 1 : 0;
        }
        const char *section = hasQuery ? "RESULTS" : "RECENTLY PLAYED";
        if (row == 0) {
            placePhoneText(searchSection_, {.x = 50.0F, .y = 208.0F, .width = 260.0F, .height = 20.0F}, "$font15", 10,
                           "7C8882", "Cross  Type to search", false, "left");
        } else if (listCount > 0) {
            placePhoneText(searchSection_, {.x = 46.0F, .y = 224.0F, .width = 420.0F, .height = 20.0F}, "$font15", 10,
                           "7C8882", section, false, "left");
        }
        const float listTop = row == 0 ? 242.0F : 250.0F;
        if (listCount == 0) {
            const bool busy = hasQuery && library.searching != 0;
            const char *emptyTitle = hasQuery ? (busy ? "Searching..." : "No results found") : "Search Spotify";
            const char *emptySub = hasQuery ? (busy ? "Looking through Spotify" : "Try another artist, song or album")
                                            : "Find songs, albums and playlists";
            placePhoneText(searchEmptyTitle_, {.x = 40.0F, .y = 338.0F, .width = 432.0F, .height = 38.0F}, "$font14",
                           23, "FFFFFF", emptyTitle, true, "center");
            placePhoneText(searchEmptySub_, {.x = 40.0F, .y = 382.0F, .width = 432.0F, .height = 28.0F}, "$font15", 14,
                           "8F9893", emptySub, false, "center");
        } else {
            int32_t first = 0;
            if (row == 1 && index >= 5) {
                first = index - 4;
            }
            const int32_t maxFirst = listCount > 5 ? listCount - 5 : 0;
            if (first > maxFirst) {
                first = maxFirst;
            }
            for (int32_t i = 0; i < 5; i++) {
                const int32_t itemIndex = first + i;
                if (itemIndex >= listCount) {
                    resultTitle_[i].setVisible(false);
                    resultSub_[i].setVisible(false);
                    resultImage_[i].hide();
                    continue;
                }
                const PhoneItem &item = hasQuery ? library.results[itemIndex] : library.recent[itemIndex];
                const float y = listTop + static_cast<float>(i) * 88.0F;
                const bool focused = row == 1 && index == itemIndex;
                if (focused) {
                    appCanvas_.drawRound({.x = 28.0F, .y = y - 2.0F, .width = 456.0F, .height = 82.0F}, 18.0F, green, 1.0);
                    appCanvas_.drawRound({.x = 30.0F, .y = y, .width = 452.0F, .height = 78.0F}, 16.0F, 0x1A2820, 1.0);
                } else {
                    appCanvas_.drawRound({.x = 30.0F, .y = y, .width = 452.0F, .height = 78.0F}, 16.0F, 0x111A15, 1.0);
                    appCanvas_.drawRound({.x = 30.0F, .y = y - 1.0F, .width = 452.0F, .height = 1.0F}, 0.0F, 0x23322A,
                                         0.8);
                }
                /* Artwork. */
                const Box artBox = {.x = 44.0F, .y = y + 7.0F, .width = 64.0F, .height = 64.0F};
                appCanvas_.drawRound(artBox, 7.0F, 0x1B2A22, 1.0);
                bool loaded = false;
                if (item.artSlot < static_cast<uint32_t>(phoneArtSlots)) {
                    const uint32_t seq = phoneArtSeq(item.artSlot);
                    if (seq != 0) {
                        const NumberedUrl url("img://0/", static_cast<int32_t>(urls::phoneArtBase + item.artSlot));
                        resultImage_[i].show(url.text(), (seq << 6) | (item.artSlot & 63u));
                        resultImage_[i].poll();
                        if (resultImage_[i].isLoaded()) {
                            resultImage_[i].place(artBox);
                            loaded = true;
                            resultLoaded[i] = true;
                        }
                    }
                }
                if (!loaded) {
                    resultImage_[i].hide();
                }
                placePhoneText(resultTitle_[i], {.x = 124.0F, .y = y + 11.0F, .width = 340.0F, .height = 28.0F},
                               "$font15", 17, "FFFFFF", item.title[0] ? item.title : "Untitled", true, "left");
                placePhoneText(resultSub_[i], {.x = 124.0F, .y = y + 40.0F, .width = 340.0F, .height = 22.0F},
                               "$font15", 13, "AEB7B2", item.subtitle, false, "left");
                static_cast<void>(loaded);
            }
        }
        const char *hint = row == 0 ? "Cross  Type     Down  Results     Circle  Back"
                                    : (row == 2 ? "Left / Right  Tab     Cross  Open     Circle  Back"
                                                : "Up/Down Move   Cross Play   Circle  Back");
        placePhoneText(appHint_, {.x = 10.0F, .y = 896.0F, .width = 492.0F, .height = 26.0F}, "$font15", 10,
                       "7C8882", hint, false, "center");
        drawBottomNav(page, row, phoneFocusIndex());

        static_cast<void>(root_.addChild(appCanvas_));
        for (int32_t i = 0; i < 5; i++) {
            if (resultLoaded[i]) {
                static_cast<void>(root_.addChild(resultImage_[i].object()));
            }
        }
        static_cast<void>(root_.addChild(pageTitle_));
        static_cast<void>(root_.addChild(searchQuery_));
        static_cast<void>(root_.addChild(searchSection_));
        static_cast<void>(root_.addChild(searchEmptyTitle_));
        static_cast<void>(root_.addChild(searchEmptySub_));
        for (int32_t i = 0; i < 5; i++) {
            static_cast<void>(root_.addChild(resultTitle_[i]));
            static_cast<void>(root_.addChild(resultSub_[i]));
        }
        addNavAndChrome();
    }

    void drawLibrary(const PhoneView &phone, const PhoneLibrary &library) {
        const int32_t row = phoneFocusRow();
        int32_t index = phoneFocusIndex();
        const int32_t page = 2;
        drawBackground();
        drawTopBar(phone);
        placePhoneText(pageTitle_, {.x = 40.0F, .y = 94.0F, .width = 432.0F, .height = 44.0F}, "$font14", 30,
                       "FFFFFF", "Your Library", true, "left");
        const int32_t count = static_cast<int32_t>(library.recentCount);
        if (index < 0) {
            index = 0;
        }
        if (index >= count && count > 0) {
            index = count - 1;
        }
        bool cardLoaded[6] = {};
        if (count == 0) {
            placePhoneText(searchEmptyTitle_, {.x = 40.0F, .y = 338.0F, .width = 432.0F, .height = 38.0F}, "$font14",
                           23, "FFFFFF", "Your library is empty", true, "center");
            placePhoneText(searchEmptySub_, {.x = 40.0F, .y = 382.0F, .width = 432.0F, .height = 28.0F}, "$font15", 14,
                           "8F9893", "Music you play will show up here", false, "center");
        } else {
            placePhoneText(searchSection_, {.x = 46.0F, .y = 146.0F, .width = 420.0F, .height = 24.0F}, "$font15", 15,
                           "D8DFDB", "Recently played", true, "left");
            const float artX[2] = {60.0F, 268.0F};
            const float rowY[3] = {184.0F, 410.0F, 636.0F};
            constexpr float artSize = 184.0F;
            for (int32_t i = 0; i < 6; i++) {
                if (i >= count) {
                    cardTitle_[i].setVisible(false);
                    cardSub_[i].setVisible(false);
                    cardImage_[i].hide();
                    cardLayer_[i].setVisible(false);
                    cardLayer_[i].mask().setVisible(false);
                    continue;
                }
                const PhoneItem &item = library.recent[i];
                const float x = artX[i % 2];
                const float y = rowY[i / 2];
                const bool focused = row == 0 && index == i;
                if (focused) {
                    appCanvas_.drawRound({.x = x - 4.0F, .y = y - 4.0F, .width = artSize + 8.0F,
                                          .height = artSize + 8.0F},
                                         15.0F, green, 1.0);
                }
                appCanvas_.drawRound({.x = x, .y = y, .width = artSize, .height = artSize}, 11.0F, 0x18251F, 1.0);
                bool loaded = false;
                if (item.artSlot < static_cast<uint32_t>(phoneArtSlots)) {
                    const uint32_t seq = phoneArtSeq(item.artSlot);
                    if (seq != 0) {
                        const NumberedUrl url("img://0/", static_cast<int32_t>(urls::phoneArtBase + item.artSlot));
                        cardImage_[i].show(url.text(), (seq << 6) | (item.artSlot & 63u));
                        cardImage_[i].poll();
                        if (cardImage_[i].isLoaded()) {
                            cardLayer_[i].mask().clear();
                            cardLayer_[i].mask().drawRound({.x = x, .y = y, .width = artSize, .height = artSize},
                                                           11.0F, 0xFFFFFF, 1.0);
                            cardLayer_[i].mask().setVisible(true);
                            cardLayer_[i].setVisible(true);
                            cardImage_[i].place({.x = x, .y = y, .width = artSize, .height = artSize});
                            loaded = true;
                            cardLoaded[i] = true;
                        }
                    }
                }
                if (!loaded) {
                    cardImage_[i].hide();
                    cardLayer_[i].setVisible(false);
                    cardLayer_[i].mask().setVisible(false);
                }
                placePhoneText(cardTitle_[i], {.x = x, .y = y + 190.0F, .width = artSize, .height = 24.0F}, "$font15",
                               14, "FFFFFF", item.title, true, "left");
                placePhoneText(cardSub_[i], {.x = x, .y = y + 213.0F, .width = artSize, .height = 20.0F}, "$font15",
                               11, "9AA49E", item.subtitle, false, "left");
                static_cast<void>(loaded);
            }
        }
        const char *hint = row == 2 ? "Left / Right  Tab     Cross  Open     Circle  Back"
                                    : "D-pad Move   Cross Play   Down  Nav     Circle  Back";
        placePhoneText(appHint_, {.x = 10.0F, .y = 896.0F, .width = 492.0F, .height = 26.0F}, "$font15", 10,
                       "7C8882", hint, false, "center");
        drawBottomNav(page, row, phoneFocusIndex());

        static_cast<void>(root_.addChild(appCanvas_));
        for (int32_t i = 0; i < 6; i++) {
            if (cardLoaded[i]) {
                static_cast<void>(root_.addChild(cardLayer_[i].mask()));
                static_cast<void>(root_.addChild(cardLayer_[i]));
            }
        }
        static_cast<void>(root_.addChild(pageTitle_));
        static_cast<void>(root_.addChild(searchSection_));
        static_cast<void>(root_.addChild(searchEmptyTitle_));
        static_cast<void>(root_.addChild(searchEmptySub_));
        for (int32_t i = 0; i < 6; i++) {
            static_cast<void>(root_.addChild(cardTitle_[i]));
            static_cast<void>(root_.addChild(cardSub_[i]));
        }
        addNavAndChrome();
    }

    void drawDetail(const PhoneView &phone, const PhoneLibrary &library) {
        (void)library;
        const int32_t row = phoneFocusRow();
        int32_t index = phoneFocusIndex();
        const int32_t navPage = phoneNavPage();
        static PhoneDetail detail;
        if (!readPhoneDetail(detail)) {
            detail = PhoneDetail{};
        }
        drawBackground();
        drawTopBar(phone);

        const int32_t count = static_cast<int32_t>(detail.trackCount);
        if (index < 0) {
            index = 0;
        }
        if (index >= count && count > 0) {
            index = count - 1;
        }
        const float artSize = 132.0F;
        const Box artBox = {.x = 44.0F, .y = 98.0F, .width = artSize, .height = artSize};
        appCanvas_.drawRound({.x = 44.0F, .y = 98.0F, .width = artSize, .height = artSize}, 11.0F, 0x18251F, 1.0);
        bool detailLoaded = false;
        if (detail.artSlot < static_cast<uint32_t>(phoneArtSlots)) {
            const uint32_t seq = phoneArtSeq(detail.artSlot);
            if (seq != 0) {
                const NumberedUrl url("img://0/", static_cast<int32_t>(urls::phoneArtBase + detail.artSlot));
                detailImage_.show(url.text(), (seq << 6) | (detail.artSlot & 63u));
                detailImage_.poll();
                if (detailImage_.isLoaded()) {
                    detailLayer_.mask().clear();
                    detailLayer_.mask().drawRound(artBox, 11.0F, 0xFFFFFF, 1.0);
                    detailLayer_.mask().setVisible(true);
                    detailLayer_.setVisible(true);
                    detailImage_.place(artBox);
                    detailLoaded = true;
                }
            }
        }
        if (!detailLoaded) {
            detailImage_.hide();
            detailLayer_.setVisible(false);
            detailLayer_.mask().setVisible(false);
        }
        const char *title = detail.title[0] ? detail.title : "Album";
        size_t titleLen = 0;
        while (title[titleLen] && titleLen < 60) {
            titleLen++;
        }
        const int32_t titleSize = titleLen <= 22 ? 24 : (titleLen <= 34 ? 20 : 17);
        placePhoneText(pageTitle_, {.x = 194.0F, .y = 112.0F, .width = 274.0F, .height = 62.0F}, "$font14", titleSize,
                       "FFFFFF", title, true, "left");
        placePhoneText(detailSubtitle_, {.x = 194.0F, .y = 156.0F, .width = 274.0F, .height = 24.0F}, "$font15", 13,
                       "9AA49E", detail.subtitle[0] ? detail.subtitle : "Album", false, "left");

        if (count == 0) {
            placePhoneText(searchEmptyTitle_, {.x = 40.0F, .y = 320.0F, .width = 432.0F, .height = 38.0F}, "$font14",
                           22, "FFFFFF", detail.uri[0] ? "Loading tracks..." : "Nothing to show", true, "center");
            placePhoneText(searchEmptySub_, {.x = 40.0F, .y = 362.0F, .width = 432.0F, .height = 28.0F}, "$font15", 14,
                           "8F9893", "Fetching the track list", false, "center");
        } else {
            int32_t first = 0;
            if (row == 0 && index >= 6) {
                first = index - 5;
            }
            const int32_t maxFirst = count > 6 ? count - 6 : 0;
            if (first > maxFirst) {
                first = maxFirst;
            }
            for (int32_t i = 0; i < 6; i++) {
                const int32_t itemIndex = first + i;
                if (itemIndex >= count) {
                    detailNum_[i].setVisible(false);
                    detailTitle_[i].setVisible(false);
                    detailSub_[i].setVisible(false);
                    continue;
                }
                const PhoneItem &item = detail.tracks[itemIndex];
                const float y = 248.0F + static_cast<float>(i) * 92.0F;
                const bool focused = row == 0 && index == itemIndex;
                if (focused) {
                    appCanvas_.drawRound({.x = 28.0F, .y = y - 2.0F, .width = 456.0F, .height = 82.0F}, 18.0F, green, 1.0);
                    appCanvas_.drawRound({.x = 30.0F, .y = y, .width = 452.0F, .height = 78.0F}, 16.0F, 0x1A2820, 1.0);
                } else {
                    appCanvas_.drawRound({.x = 30.0F, .y = y, .width = 452.0F, .height = 78.0F}, 16.0F, 0x111A15, 1.0);
                    appCanvas_.drawRound({.x = 30.0F, .y = y - 1.0F, .width = 452.0F, .height = 1.0F}, 0.0F, 0x23322A,
                                         0.8);
                }
                char number[12];
                TextWriter numOut(number);
                numOut.append(itemIndex + 1);
                placePhoneText(detailNum_[i], {.x = 46.0F, .y = y + 15.0F, .width = 30.0F, .height = 24.0F}, "$font15", 13,
                               focused ? "1ED760" : "8F9893", number, false, "left");
                placePhoneText(detailTitle_[i], {.x = 86.0F, .y = y + 11.0F, .width = 370.0F, .height = 28.0F},
                               "$font15", 16, "FFFFFF", item.title, true, "left");
                placePhoneText(detailSub_[i], {.x = 86.0F, .y = y + 40.0F, .width = 370.0F, .height = 22.0F},
                               "$font15", 13, "AEB7B2", item.subtitle, false, "left");
            }
        }
        const char *hint = row == 2 ? "Left / Right  Tab     Cross  Open     Circle  Back"
                                    : "Up/Down Select   Cross Play Track   Down Nav   Circle Back";
        placePhoneText(appHint_, {.x = 10.0F, .y = 896.0F, .width = 492.0F, .height = 26.0F}, "$font15", 10,
                       "7C8882", hint, false, "center");
        drawBottomNav(navPage, row, phoneFocusIndex());

        static_cast<void>(root_.addChild(appCanvas_));
        if (detailLoaded) {
            static_cast<void>(root_.addChild(detailLayer_.mask()));
            static_cast<void>(root_.addChild(detailLayer_));
        }
        static_cast<void>(root_.addChild(pageTitle_));
        static_cast<void>(root_.addChild(detailSubtitle_));
        static_cast<void>(root_.addChild(searchEmptyTitle_));
        static_cast<void>(root_.addChild(searchEmptySub_));
        for (int32_t i = 0; i < 6; i++) {
            static_cast<void>(root_.addChild(detailNum_[i]));
            static_cast<void>(root_.addChild(detailTitle_[i]));
            static_cast<void>(root_.addChild(detailSub_[i]));
        }
        addNavAndChrome();
    }

    bool build() {
        if (!root_.openRoot() || !appCanvas_.create(root_) || !tileCanvas_.create(root_) ||
            !coverLayer_.create(root_) || !cover_.create(coverLayer_) || !appBackground_.create() ||
            !appBrand_.createPlain(root_) || !appStatus_.createPlain(root_) || !appTitle_.createPlain(root_) ||
            !appArtist_.createPlain(root_) || !appSub_.createPlain(root_) || !appElapsed_.createPlain(root_) ||
            !appDuration_.createPlain(root_) || !appHint_.createPlain(root_) || !navHome_.createPlain(root_) ||
            !navSearch_.createPlain(root_) || !navLibrary_.createPlain(root_) || !tileLabel_.createPlain(root_) ||
            !pageTitle_.createPlain(root_) || !searchQuery_.createPlain(root_) || !searchSection_.createPlain(root_) ||
            !searchEmptyTitle_.createPlain(root_) || !searchEmptySub_.createPlain(root_) ||
            !detailSubtitle_.createPlain(root_) || !detailLayer_.create(root_) || !detailImage_.create(detailLayer_)) {
            log("[ol] gfx phone ui failed");
            return false;
        }
        for (int32_t i = 0; i < 5; i++) {
            if (!resultTitle_[i].createPlain(root_) || !resultSub_[i].createPlain(root_) ||
                !resultImage_[i].create(root_)) {
                log("[ol] gfx phone search ui failed");
                return false;
            }
        }
        for (int32_t i = 0; i < 6; i++) {
            if (!cardTitle_[i].createPlain(root_) || !cardSub_[i].createPlain(root_) ||
                !cardLayer_[i].create(root_) || !cardImage_[i].create(cardLayer_[i]) ||
                !detailNum_[i].createPlain(root_) || !detailTitle_[i].createPlain(root_) ||
                !detailSub_[i].createPlain(root_)) {
                log("[ol] gfx phone library ui failed");
                return false;
            }
        }
        tileLabel_.set("scaleX", 0.85F);
        hideAll();
        return true;
    }

    gfx::Object root_;
    gfx::Shape appCanvas_;
    gfx::Shape tileCanvas_;
    gfx::MaskedLayer coverLayer_;
    gfx::Image cover_;
    gfx::Gradient appBackground_;
    gfx::Text appBrand_;
    gfx::Text appStatus_;
    gfx::Text appTitle_;
    gfx::Text appArtist_;
    gfx::Text appSub_;
    gfx::Text appElapsed_;
    gfx::Text appDuration_;
    gfx::Text appHint_;
    gfx::Text pageTitle_;
    gfx::Text searchQuery_;
    gfx::Text searchSection_;
    gfx::Text searchEmptyTitle_;
    gfx::Text searchEmptySub_;
    gfx::Text navHome_;
    gfx::Text navSearch_;
    gfx::Text navLibrary_;
    gfx::Text tileLabel_;
    gfx::Text resultTitle_[5];
    gfx::Text resultSub_[5];
    gfx::Image resultImage_[5];
    gfx::Text cardTitle_[6];
    gfx::Text cardSub_[6];
    gfx::MaskedLayer cardLayer_[6];
    gfx::Image cardImage_[6];
    gfx::Text detailSubtitle_;
    gfx::MaskedLayer detailLayer_;
    gfx::Image detailImage_;
    gfx::Text detailNum_[6];
    gfx::Text detailTitle_[6];
    gfx::Text detailSub_[6];
    bool ready_ = false;
    uint32_t failures_ = 0;
    uint32_t retryAt_ = 0;
};

/* Render-thread state. The view is too large for that thread's stack. */
MenuObjects objects;
PhoneObjects phoneObjects;
PhoneView phoneView = {};
View view = {};

/* Shared with the tick. */
Atomic<bool> complete; /* all images were there in the last render */
Atomic<uint32_t> lastRender;

void dropObjects() {
    complete.store(false);
    objects.forget();
    for (const Feature *feature : menuDefinition.features) {
        if (feature->hudGone) {
            feature->hudGone();
        }
    }
}

void renderFeatures() {
    for (const Feature *feature : menuDefinition.features) {
        if (feature->render) {
            feature->render();
        }
    }
}

void dropPhoneObjects() {
    phoneObjects.forget();
}

} // namespace

void resetRendering() {
    gfx::init();
    resetHud();
    resetPhone();
    dropObjects();
    dropPhoneObjects();
    lastRender.store(0);
}

bool isRenderReady() {
    constexpr uint32_t staleFrames = 30; /* without a HUD render, after which the menu counts as off screen */
    return complete.load() && frameNumber() - lastRender.load() <= staleFrames;
}

void renderMenu(const void *holder) {
    if (void *phone = holder ? selectPhone(holder, dropPhoneObjects) : nullptr) {
        gfx::setMovie(phone);
        if (phoneObjects.prepare()) {
            static_cast<void>(readPhoneView(phoneView));
            PhoneHomeInfo home = {};
            if (phoneObjects.rootValue()) {
                static_cast<void>(readPhoneHomeState(phoneObjects.rootValue(), home));
            }
            const bool appOpen = phoneAppOpen();
            publishPhoneHomeState(home.valid, home.newsSelected);
            updatePhoneStockLabel(home.homeArray, home.valid && home.newsSelected && !appOpen);
            updatePhoneStockIcon(home.homeArray, home.valid);
            static bool lastValid = false;
            static bool lastSelected = false;
            static bool lastStale = false;
            static bool lastApp = false;
            static int32_t lastIcons = -1;
            static int32_t lastContainers = -1;
            static int32_t lastRootKids = -1;
            static int32_t lastSelectedIndex = -2;
            static int32_t lastFirstIcons = -1;
            static uint32_t lastLogFrame = 0;
            const uint32_t frame = frameNumber();
            const bool changed = home.valid != lastValid || home.newsSelected != lastSelected ||
                                 home.stale != lastStale || appOpen != lastApp || home.icons != lastIcons ||
                                 home.containers != lastContainers || home.rootChildren != lastRootKids ||
                                 home.selectedIndex != lastSelectedIndex || home.firstIcons != lastFirstIcons;
            if (changed || (!home.valid && frame - lastLogFrame >= 180)) {
                char line[320];
                TextWriter out(line);
                out.append("[ol] phone home: valid=", home.valid ? 1 : 0, " stale=", home.stale ? 1 : 0,
                           " app=", appOpen ? 1 : 0, " rootKids=", home.rootChildren, " boxes=", home.containers,
                           " idx=", home.homeIndex, " kids=", home.childCount, " icons=", home.icons,
                           " sel=", home.selectedIndex, " news=", home.newsSelected ? 1 : 0,
                           " firstIcons=", home.firstIcons, " measured=", home.firstMeasured,
                           " firstNews=", home.firstNews ? 1 : 0, " firstLast=", home.firstLast ? 1 : 0,
                           " large=");
                out.appendFixed(home.largest, 1);
                out.append(" runner=");
                out.appendFixed(home.runnerUp, 1);
                log(out.text());
                lastValid = home.valid;
                lastSelected = home.newsSelected;
                lastStale = home.stale;
                lastApp = appOpen;
                lastIcons = home.icons;
                lastContainers = home.containers;
                lastRootKids = home.rootChildren;
                lastSelectedIndex = home.selectedIndex;
                lastFirstIcons = home.firstIcons;
                lastLogFrame = frame;
            }
            if (appOpen) {
                phoneObjects.drawApp(phoneView);
            } else if (home.valid && !home.stale) {
                phoneObjects.drawTile(home.newsSelected, home.box);
            } else {
                phoneObjects.hideAll();
            }
            notePhoneRendered();
        }
        return;
    }
    void *movie = holder ? selectHud(holder, dropObjects) : nullptr;
    gfx::setMovie(movie);
    if (!movie || !objects.prepare() || !copyView(view)) {
        return;
    }
    renderFeatures();
    /* The game clears its GFx display list every frame, so everything is set again on every render,
     * not only when it changes. Otherwise it flashes for a single frame and disappears. */
    const bool loaded = objects.loadImages();
    if (loaded) {
        lastRender.store(frameNumber());
        if (!complete.exchange(true)) {
            log("[ol] gfx menu ready");
        }
    }
    objects.updateOverlay(view.overlay);
    if (!view.menuOpen || !loaded || isGamePaused()) {
        objects.hideMenu();
        return;
    }
    objects.updateMenu(view);
    if (view.hasPicture) {
        restorePreview(view.picture);
    }
}

} // namespace ol
