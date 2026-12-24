// The panel of the Windows and Linux editors (DesktopEditor.hpp): written
// against Win32 + GDI+; on Linux, LinuxPlatform.hpp / LinuxGdiplus.hpp
// provide the names it uses. Each platform's window: WindowsEditor.cpp /
// LinuxEditor.cpp.
#include "DesktopEditor/DesktopEditor.hpp"
#include "OxoSynth2VST3/source/OxoSynth2Controller.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/base/keycodes.h"
#include "OxoSynth2Identity.h"
#include "EditorCore/Storage.hpp"
#include "EditorCore/Trash.hpp"
#include "EditorCore/UpdateCheck.hpp"
#include "Windows_Build/Source/WindowsZoomSettings.hpp"
#if defined(_WIN32)
#include <shellapi.h>
#endif
#include <cstring>

#include <algorithm>
#include <numeric>
#include <unordered_map>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <sstream>
#include <string_view>

using namespace Steinberg;
using namespace Gdiplus;

namespace oxo {
namespace {
constexpr uint64_t kWheelRunMs = 300; // wheel events closer than this = one run (wheel())
constexpr float kPi = 3.14159265358979323846f;
constexpr int kPanel=themes::kPanel, kHeader=themes::kHeader, kHeaderText=themes::kHeaderText,
              kLabel=themes::kLabel, kKnob=themes::kKnobBody, kKnobHighlight=themes::kKnobGradient,
              kDial=themes::kKnobDial, kButton=themes::kButton, kLed=themes::kLed, kRadio=themes::kRadio,
              kDisplayText=themes::kDisplayText, kDisplayTop=themes::kDisplayTop,
              kDisplayBottom=themes::kDisplayBottom;
constexpr int kThemeCommand=1000; // theme menu items: kThemeCommand + index into the picks
constexpr const wchar_t* kProjectURL=L"https://github.com/chab/oxo_synth2"; // SynthPanelView.projectURL
// What the desktop calls these.
#if defined(_WIN32)
constexpr const wchar_t* kShowInFiles=L"Show in Explorer";
constexpr const wchar_t* kTrash=L"Recycle Bin";
#else
constexpr const wchar_t* kShowInFiles=L"Show in file manager";
constexpr const wchar_t* kTrash=L"Trash";
#endif
// Theme.lcdText (Shared/SynthControls.swift): fixed browser / LCD text.
constexpr int kLcdText=0xE0FFFF;
// Regions redrawn on their own (design coordinates).
const RectF kTuningStatusRect(233,5,121,22), kTuningDialogRect(222,31,280,185);
constexpr float kTuningRowsTop = 67.f, kTuningRowStep = 23.f;
const RectF kLcdRect(50,484,432,70), kGridRect(548,505,216,28), kBrowserRect(6,34,758,444);

Color rgb(int rgbValue) { return Color(255, (rgbValue>>16)&255, (rgbValue>>8)&255, rgbValue&255); }
Color muted(const Color& c, float factor) {
    return Color(255, BYTE(c.GetR()*factor), BYTE(c.GetG()*factor), BYTE(c.GetB()*factor));
}
void fill(Graphics& g, const Color& c, float x,float y,float w,float h) {
    SolidBrush b(c); g.FillRectangle(&b, x,y,w,h);
}
void stroke(Graphics& g, const Color& c, float x,float y,float w,float h,float width=1) {
    Pen p(c,width); g.DrawRectangle(&p,x,y,w,h);
}
// Bank list order (UI only: hook indices, slot numbers and host state are
// untouched): digits compare as numbers ("Bank 2" < "Bank 10"), letters
// case-insensitively.
bool NaturalLess(const std::wstring& a, const std::wstring& b) {
    size_t i=0,j=0;
    while(i<a.size() && j<b.size()) {
        if(a[i]>=L'0' && a[i]<=L'9' && b[j]>=L'0' && b[j]<=L'9') {
            const size_t ai=i,bj=j;
            while(i<a.size() && a[i]>=L'0' && a[i]<=L'9') ++i;
            while(j<b.size() && b[j]>=L'0' && b[j]<=L'9') ++j;
            size_t nzA=ai,nzB=bj;
            while(nzA<i && a[nzA]==L'0') ++nzA;
            while(nzB<j && b[nzB]==L'0') ++nzB;
            const size_t la=i-nzA,lb=j-nzB;
            if(la!=lb) return la<lb;
            for(size_t k=0;k<la;k++) if(a[nzA+k]!=b[nzB+k]) return a[nzA+k]<b[nzB+k];
            // Stable equal-value tie break: fewer leading zeroes first.
            if(i-ai!=j-bj) return i-ai<j-bj;
        } else {
            const wchar_t ac=wchar_t(std::towlower(a[i])),bc=wchar_t(std::towlower(b[j]));
            if(ac!=bc) return ac<bc;
            ++i;++j;
        }
    }
    return i==a.size() && j!=b.size();
}
} // namespace

// Text is drawn as antialiased outlines in design-space coordinates: unlike
// grid-fitted glyph bitmaps, the letter positions do not snap to different
// pixels while the VST3 view is resized, and the ink bounds centre short LCD
// values. Fixed-size, natural-proportion text: long labels are ellipsized
// instead of shrinking the font; a shared ascender / descender reference
// keeps every baseline stable. Building an outline (AddString) is the
// expensive part, so each one is built ONCE per (text, size, box width,
// font) and then only filled.
class TextCache {
public:
    struct Shape {
        std::unique_ptr<GraphicsPath> path; // at the origin; null = nothing fits
        RectF ink;                          // its ink bounds
        float refY = 0, refH = 0;           // the line's reference ink ("Agjpqy")
        bool cut = false;                   // ellipsized to fit
    };
    TextCache() : segoe_(L"Segoe UI"), consolas_(L"Consolas") {
        format_.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
    }
    const Shape& get(const std::wstring& s, float fontSize, float maxInkWidth, bool mono) {
        std::wstring key=s;
        key+=L'\x1f';key+=std::to_wstring(std::lround(fontSize*100));
        key+=L'\x1f';key+=std::to_wstring(std::lround(maxInkWidth*100));
        key+=mono?L'm':L's';
        if(const auto it=shapes_.find(key); it!=shapes_.end()) return it->second;
        if(shapes_.size()>=kMaxShapes) shapes_.clear(); // LCD readouts / names come and go
        return shapes_.emplace(std::move(key),build(s,fontSize,maxInkWidth,mono)).first->second;
    }

private:
    static constexpr size_t kMaxShapes=4096;
    bool make(const std::wstring& s, float size, bool mono, GraphicsPath& path, RectF& bounds) const {
        return path.AddString(s.c_str(),-1,mono?&consolas_:&segoe_,FontStyleBold,size,PointF(0.f,0.f),&format_)==Ok &&
               path.GetBounds(&bounds)==Ok;
    }
    Shape build(const std::wstring& s, float size, float maxInkWidth, bool mono) const {
        Shape shape;
        auto path=std::make_unique<GraphicsPath>();
        if(!make(s,size,mono,*path,shape.ink)) return shape;
        if(shape.ink.Width>maxInkWidth) {
            // Reserve the full-size ellipsis and find the longest fitting prefix.
            const std::wstring ellipsis(1,wchar_t(0x2026));
            GraphicsPath dots;
            RectF dotBounds{};
            if(!make(ellipsis,size,mono,dots,dotBounds) || dotBounds.Width>maxInkWidth) return shape;
            size_t low=0,high=s.size();
            while(low<high) {
                const size_t mid=low+(high-low+1)/2;
                GraphicsPath probe;
                RectF probeBounds{};
                if(!make(s.substr(0,mid)+ellipsis,size,mono,probe,probeBounds)) return shape;
                if(probeBounds.Width<=maxInkWidth) low=mid; else high=mid-1;
            }
            std::wstring shortened=s.substr(0,low);
            // Windows wchar_t is UTF-16; don't cut a surrogate pair in half.
            if(!shortened.empty() && shortened.back()>=wchar_t(0xD800) && shortened.back()<=wchar_t(0xDBFF))
                shortened.pop_back();
            path->Reset();
            if(!make(shortened+ellipsis,size,mono,*path,shape.ink)) return shape;
            shape.cut=true;
        }
        GraphicsPath reference;
        RectF metrics{};
        if(!make(L"Agjpqy",size,mono,reference,metrics)) return shape;
        shape.refY=metrics.Y;
        shape.refH=metrics.Height;
        shape.path=std::move(path);
        return shape;
    }
    FontFamily segoe_, consolas_;
    StringFormat format_;
    std::unordered_map<std::wstring, Shape> shapes_;
};

namespace {
// Font size is chosen by the control, NEVER reduced to fit the string.
float textFontSize(float size) { return size<13.f ? std::max(10.8f,size*1.08f) : size; }
// The browser's bank names (drawBrowser, the tooltip's cut test).
constexpr float kBankNameW=116.f, kBankNameSize=10.5f;
constexpr float kTipTextSize=10.f, kTipPad=6.f, kTipH=17.f, kTipMargin=4.f;
Color blend(const Color& background, const Color& foreground, float amount) {
    amount=std::clamp(amount,0.f,1.f);
    auto part=[&](BYTE back, BYTE front) {
        return BYTE(std::lround(back*(1.f-amount)+front*amount));
    };
    return Color(255,part(background.GetR(),foreground.GetR()),
                 part(background.GetG(),foreground.GetG()),
                 part(background.GetB(),foreground.GetB()));
}
void roundedPath(GraphicsPath& path,float x,float y,float w,float h,float radius) {
    const float d=std::min(2.f*radius,std::min(w,h));
    path.AddArc(x,y,d,d,180,90);
    path.AddArc(x+w-d,y,d,d,270,90);
    path.AddArc(x+w-d,y+h-d,d,d,0,90);
    path.AddArc(x,y+h-d,d,d,90,90);
    path.CloseFigure();
}
void roundedFill(Graphics& g, const Color& color,float x,float y,float w,float h,float radius) {
    GraphicsPath path;roundedPath(path,x,y,w,h,radius);
    SolidBrush brush(color);g.FillPath(&brush,&path);
}
void roundedOutline(Graphics& g, const Color& color,float x,float y,float w,float h,float radius,float width=1.f) {
    GraphicsPath path;roundedPath(path,x,y,w,h,radius);
    Pen pen(color,width);g.DrawPath(&pen,&path);
}
// Match the original SwiftUI LED shadow: bloom only when the LED is on.
// This is a small, transparent radial halo, not an enlarged solid LED.
void led(Graphics& g, const Color& c, float x,float y,float radius=3, bool glowing=false) {
    if(glowing) {
        // Two small translucent SolidBrush halos avoid the PathGradientBrush
        // used in v10, which is suspected of hanging some VST3 host paints.
        // SolidBrush/FillEllipse are also used by the working v9 editor.
        const float outerRadius=radius+3.f;
        const float innerRadius=radius+1.5f;
        SolidBrush outer(Color(22,c.GetR(),c.GetG(),c.GetB()));
        SolidBrush inner(Color(40,c.GetR(),c.GetG(),c.GetB()));
        g.FillEllipse(&outer,x-outerRadius,y-outerRadius,2.f*outerRadius,2.f*outerRadius);
        g.FillEllipse(&inner,x-innerRadius,y-innerRadius,2.f*innerRadius,2.f*innerRadius);
    }
    SolidBrush b(c);
    g.FillEllipse(&b,x-radius,y-radius,2*radius,2*radius);
    Pen edge(Color(130,0,0,0),.65f);
    g.DrawEllipse(&edge,x-radius,y-radius,2*radius,2*radius);
}
void darkButton(Graphics& g, Color face, float x,float y,float w,float h, bool hovered=false) {
    GraphicsPath path;roundedPath(path,x,y,w,h,3.f);
    // Highlight the button face without changing its size or text layout.
    // Hover is visual only; existing click/parameter behaviour is unchanged.
    if (hovered) face=blend(face,rgb(0xFFFFFF),.07f);
    LinearGradientBrush grad(PointF(x,y),PointF(x,y+h),blend(face,rgb(0xFFFFFF),.10f),face);
    g.FillPath(&grad,&path);
    Pen edge(Color(170,0,0,0),1.f); // Identical outline when hovered.
    g.DrawPath(&edge,&path);
}
// ThemeStore.shared: one themes.json per process, shared by every editor.
// remember() writes once the edit settles (the theme editor streams edits).
struct SharedThemes {
    themes::Store store{storage::Root()/"themes.json"};
    ULONGLONG writeDue=0;
    void remember(const themes::Palette& p) { if(store.Remember(p)) writeDue=GetTickCount64()+400; }
    void flush(bool now) {
        if(writeDue && (now || GetTickCount64()>=writeDue)) {writeDue=0;store.Write();}
    }
    // The Windows port's theme FILES: <data folder>\Themes\*.json (portable:
    // Synth2_Data\Themes), listed after the saved themes; read each time a
    // list is shown, so files dropped in Explorer appear at once.
    std::vector<themes::Named> fileThemes() const {
        return themes::WithoutFactoryCopies(themes::LoadFolder(storage::Root()/"Themes"));
    }
    // The palette of an instance without a session theme. Re-reads the
    // file: the last pick may come from another process.
    themes::Palette startPalette() {
        if(writeDue) flush(true); else store.Load();
        return store.Current();
    }
};
SharedThemes& sharedThemes() {
    static SharedThemes shared;
    return shared;
}

} // namespace
themes::Store& DesktopEditor::themeStore() { return sharedThemes().store; }
std::vector<themes::Named> DesktopEditor::themeFiles() { return sharedThemes().fileThemes(); }

DesktopEditor::DesktopEditor(OxoSynth2Controller* controller)
    : CPluginView(nullptr), controller_(controller) {
    if(controller_) hooks_=controller_->MakeHooks();
    // Like the palette below: the session's size, else the last one the user
    // picked, pinned to the session.
    const int32_t session=hooks_.editorZoom ? hooks_.editorZoom(hooks_.ctx) : 0;
    if(session>0) {
        zoomWidth_=std::clamp(int(std::lround(double(kDesignWidth)*session/OXO_EDITOR_ZOOM_100)),kMinWidth,kMaxWidth);
    } else {
        // Prefer last accepted user zoom in the active standard/portable data folder.
        // Keep the original 700px (~91%) first-run default for compatibility.
        zoomWidth_=winzoom::LoadWidth(storage::Root(),700,kMinWidth,kMaxWidth);
        pinSessionZoom();
    }
    rect=sizedRect(deviceWidth(zoomWidth_));
    if(startGraphics()) textCache_=std::make_unique<TextCache>();
    constructLayout();
    buildLearnRects();
    // SynthModel.init: the session's palette, else the last one picked;
    // either way pinned to the session.
    const auto restored=hooks_.themeText ? themes::FromStateText(hooks_.themeText(hooks_.ctx)) : std::nullopt;
    theme_=restored ? *restored : sharedThemes().startPalette();
    for(size_t i=0;i<colors_.size();++i) colors_[i]=rgb(int(theme_[i]));
    if(hooks_.setThemeText) hooks_.setThemeText(hooks_.ctx,themes::StateText(theme_).c_str());
}
DesktopEditor::~DesktopEditor() {
    sharedThemes().flush(true);
    closeThemeEditor();
    removedFromParent();
    textCache_.reset(); // before GDI+ goes
    endGraphics();
}
tresult PLUGIN_API DesktopEditor::queryInterface(const TUID iid,void** obj) {
#if defined(_WIN32)
    QUERY_INTERFACE(iid,obj,IPlugViewContentScaleSupport::iid,IPlugViewContentScaleSupport)
#endif
    return CPluginView::queryInterface(iid,obj);
}
int DesktopEditor::deviceWidth(int zoomWidth) const {
    return int(std::lround(float(zoomWidth)*scale_));
}
int DesktopEditor::zoomWidthOf(int deviceWidth) const {
    return std::clamp(int(std::lround(float(deviceWidth)/scale_)),kMinWidth,kMaxWidth);
}
ViewRect DesktopEditor::sizedRect(int deviceWidth) {
    return ViewRect(0,0,deviceWidth,int(std::lround(deviceWidth*560.0/770.0)));
}
void DesktopEditor::saveZoomWidth(int zoomWidth) {
    zoomWidth_=zoomWidth;
    winzoom::SaveWidth(storage::Root(),zoomWidth,kMinWidth,kMaxWidth);
    pinSessionZoom();
}
void DesktopEditor::pinSessionZoom() const {
    if(hooks_.setEditorZoom)
        hooks_.setEditorZoom(hooks_.ctx,int32_t(std::lround(double(zoomWidth_)*OXO_EDITOR_ZOOM_100/kDesignWidth)));
}
tresult PLUGIN_API DesktopEditor::setContentScaleFactor(ScaleFactor factor) {
    if(!(factor>0.f)) return kInvalidArgument;
    if(std::fabs(factor-scale_)<0.001f) return kResultTrue;
    // Open (a move to a monitor of another scale): keep this window's own
    // zoom, which may differ from the saved one (another instance's, or the
    // host's restored size).
    const int zoom=window_ ? zoomWidthOf(rect.getWidth()) : zoomWidth_;
    scale_=factor;
    ViewRect r=sizedRect(deviceWidth(zoom));
    if(window_ && plugFrame) {
        // the host's own adjustments that follow are not the user's (Cubase
        // trims a few pixels): settle again
        sizeSettledAt_=GetTickCount64()+kSizeSettleMs;
        scaleResizeWidth_=r.getWidth();
        if(plugFrame->resizeView(this,&r)!=kResultOk) scaleResizeWidth_=-1;
    } else {
        rect=r; // not open yet: the host reads it with getSize
    }
    return kResultTrue;
}
tresult PLUGIN_API DesktopEditor::checkSizeConstraint(ViewRect* r) {
    if(!r) return kInvalidArgument;
    int width=std::clamp(int(r->getWidth()),deviceWidth(kMinWidth),deviceWidth(kMaxWidth));
    r->right=r->left+width;
    r->bottom=r->top+int(std::lround(width*560.0/770.0));
    return kResultTrue;
}
tresult PLUGIN_API DesktopEditor::onSize(ViewRect* r) {
    if(!r) return kInvalidArgument;
    const bool changed=r->getWidth()!=rect.getWidth();
    rect=*r;
    layoutChild();
    // A zoom requested in this editor is stored at once. Some hosts send an
    // initial onSize at their own default: host resizes count only once the
    // editor has settled (the user dragging the host's frame), saved when
    // they stop, and only when the width changes (Cubase repeats onSize at
    // the same size while the mouse moves over its window). A resize for a
    // new scale factor keeps the zoom: nothing to save. Hosts may round our
    // requested widths by a pixel (Cubase: 723 -> 722 at 125%).
    if(scaleResizeWidth_>=0 && std::abs(scaleResizeWidth_-rect.getWidth())<=1) {
        scaleResizeWidth_=-1;
    } else if(!resizeDragging_ && requestedZoomWidth_>=0 && std::abs(requestedZoomWidth_-rect.getWidth())<=1) {
        requestedZoomWidth_=-1;
        pendingSizeSave_=-1;
        saveZoomWidth(requestedZoom_);
    } else if(changed && !resizeDragging_ && window_ && GetTickCount64()>=sizeSettledAt_) {
        // the host's frame resized us: remember it once the drag stops
        pendingSizeSave_=zoomWidthOf(rect.getWidth());
        pendingSizeSaveAt_=GetTickCount64()+kSizeSaveDelayMs;
    }
    return kResultTrue;
}
void DesktopEditor::savePendingSize(bool now) {
    if(pendingSizeSave_<0 || (!now && GetTickCount64()<pendingSizeSaveAt_)) return;
    saveZoomWidth(pendingSizeSave_);
    pendingSizeSave_=-1;
}
void DesktopEditor::attachedToParent() {
    if(window_ || !systemWindow || !openWindow()) return; // the window + the 50 ms timer (tick)
    for(size_t id=0;id<knownValues_.size();++id) knownValues_[id]=value(int(id));
    sizeSettledAt_=GetTickCount64()+kSizeSettleMs;
    pendingSizeSave_=-1;
    // Critical: Json() and loadedProgram() call EnsureScanned(), which
    // scans all banks synchronously. Never call them before a background
    // scan has produced a usable revision (large libraries took ~1 min).
    const int revision=hooks_.libraryRevision ? hooks_.libraryRevision(hooks_.ctx) : 0;
    if(revision>0) { knownRevision_=revision; refreshBanks(); }
    // As the Mac editor: rescan in the background on every open, so banks
    // changed in Explorer (or zips dropped in) show up by themselves; the
    // saved index keeps the list usable meanwhile, the poll swaps it in.
    if(hooks_.startLibraryScan) hooks_.startLibraryScan(hooks_.ctx);
    repaint();
}
void DesktopEditor::removedFromParent() {
    updateCheck_.Cancel(); // no answer for a closed editor, no thread left behind
    typeMenu_=typeMenuHover_=-1;
    savePendingSize(true); // closed right after a host resize
    flash({});
    closeWindow(); // the editor object may outlive its window: no bitmaps while closed
}
int DesktopEditor::value(int id) const {
    return hooks_.getValue ? int(hooks_.getValue(hooks_.ctx,id)) : 0;
}
// SynthPanelView.ctrlSrcLabel: a MIDI ctrl source word as the mac shows it.
static std::wstring ctrlSrcLabel(int v) {
    switch(v>>8) {
    case 0xB0: {
        const int cc=v&0xFF;
        const wchar_t* name=L"cc";
        switch(cc) {
        case 1:name=L"mod wheel";break; case 2:name=L"breath";break; case 4:name=L"foot";break;
        case 5:name=L"porta time";break; case 7:name=L"volume";break; case 8:name=L"balance";break;
        case 10:name=L"pan";break; case 11:name=L"expression";break; case 64:name=L"sustain";break;
        case 65:name=L"portamento";break; case 66:name=L"sostenuto";break; case 67:name=L"soft";break;
        case 71:name=L"resonance";break; case 72:name=L"release";break; case 73:name=L"attack";break;
        case 74:name=L"cutoff";break; case 91:name=L"reverb";break; case 93:name=L"chorus";break;
        default:break;
        }
        return L"#"+std::to_wstring(cc)+L":"+name;
    }
    case 0xE0: return L"pitch bend";
    case 0xD0: return L"ch pressure";
    default: {
        if(v<=0) return L"none";
        wchar_t hex[16];
        swprintf(hex,16,L"0x%04X",unsigned(v));
        return hex;
    }
    }
}
std::wstring DesktopEditor::formatted(int id) const {
    if(id==86 || id==88) return ctrlSrcLabel(value(id));
    if(id==87 || id==89) {
        const int v=value(id);
        if(v<0) return L"none";
        if(v>=s2::kParamCount) return std::to_wstring(v);
        return toWide(hooks_.paramName ? hooks_.paramName(hooks_.ctx,v) : "");
    }
    if(!hooks_.formatValue) return std::to_wstring(value(id));
    // formatValue uses a shared scratch buffer; consume immediately.
    return toWide(hooks_.formatValue(hooks_.ctx,id,value(id)));
}
std::wstring DesktopEditor::patchName() const { return toWide(hooks_.patchName ? hooks_.patchName(hooks_.ctx) : "Init"); }
void DesktopEditor::flash(const std::wstring& text,unsigned milliseconds) {
    if(text.empty() && flashText_.empty()) return;
    flashText_=text;
    flashUntil_=text.empty() ? 0 : GetTickCount64()+milliseconds;
    invalidate(kLcdRect);
}
// SynthModel.show: an edit from the panel names the param and its value
// for 1.5 s (host automation shows nothing).
void DesktopEditor::show(int id) {
    flash(toWide(hooks_.displayName ? hooks_.displayName(hooks_.ctx,id) : "")+L":  "+formatted(id));
}

void DesktopEditor::knob(int id,const wchar_t* name,float sx,float sy,float x,float y,float size) {
    // KnobView's SwiftUI stack is centred at y+6.5, but its circular knob
    // centre is y; the label sits underneath. Avoid an extra 6.5 px offset.
    controls_.push_back({Kind::Knob,id,0,sx+x-size*.65f,sy+y-size*.65f,size*1.3f,size*1.65f,name});
}
void DesktopEditor::button(int id,const wchar_t* name,Kind kind,float sx,float sy,float x,float y,float width) {
    controls_.push_back({kind,id,0,sx+x-width/2,sy+y-8.5f,width,17,name});
}
void DesktopEditor::display(int id,float sx,float sy,float x,float y,float width) {
    controls_.push_back({Kind::Display,id,0,sx+x-width/2,sy+y-8.5f,width,17,L""});
}
void DesktopEditor::radio(int id,float sx,float sy,float x,float y,std::vector<std::wstring> choices,
                          int first,bool horizontal,bool trailing) {
    const int n=int(choices.size());
    const float step=horizontal ? (id==71 ? 44.f : 38.f) :
        (id==14 || id==31 || id==32 || id==38 ? 14.f : 13.f);
    for(int i=0;i<n;i++) {
        const float px=sx+x+(horizontal ? (i-(n-1)/2.f)*step : 0.f);
        const float py=sy+y+(horizontal ? 0.f : (i-(n-1)/2.f)*step);
        const bool iconOnly=(id==41 || id==46);
        // Original SwiftUI filter selector centre: x=196 in its section.
        // LED and label remain inside the 218px panel, not over the button.
        if(id==14) {
            controls_.push_back({Kind::Radio,id,first+i,px-22.f,py-6.f,
                                 44.f,12.f,choices[size_t(i)],0});
        } else if(id==71) {
            // Oscillator modulation destinations: retain full 'osc2' text
            // without shrinking the font; spread the three choices evenly.
            controls_.push_back({Kind::Radio,id,first+i,px-22.f,py-6.f,
                                 44.f,12.f,choices[size_t(i)],0});
        } else if(id==97) {
            // Sub octave switches need a full-width label at the same font
            // size; never shrink '-1oct' just because it is longer.
            controls_.push_back({Kind::Radio,id,first+i,
                                 sx+x-42.f+float(i)*54.f,sy+y-6.f,
                                 50.f,12.f,choices[size_t(i)],0});
        } else {
            const float width=iconOnly ? 14.f : horizontal ? step : 65.f;
            controls_.push_back({Kind::Radio,id,first+i,
                                 iconOnly ? px-7.f : px-(horizontal?step/2.f:15.f),
                                 py-6.f,width,12.f,choices[size_t(i)],trailing?1:0});
        }
    }
}
void DesktopEditor::waves(int id,float sx,float sy,float x,float y,const std::vector<int>& values,
                          const std::vector<int>& shapes) {
    // Original WaveRadio is a two-by-two 22x14 grid with a 2px gap.
    // Slightly larger cells and a 3px gap, still centred on the original x/y.
    for(size_t i=0;i<values.size();i++) {
        const float cx=sx+x+(i%2==0?-13.5f:13.5f);
        const float cy=sy+y+(i/2==0?-9.f:9.f);
        controls_.push_back({Kind::Wave,id,values[i],cx-12.f,cy-7.5f,
                             24.f,15.f,L"",shapes[i]});
    }
}
void DesktopEditor::label(float x,float y,const wchar_t* name) {
    controls_.push_back({Kind::Label,-1,0,x-40,y-8,80,16,name});
}
void DesktopEditor::badge(float x,float y,const wchar_t* name,int id) {
    controls_.push_back({Kind::Badge,id,0,x-8,y-8,16,16,name});
}

void DesktopEditor::constructLayout() {
    // Layout transcribed from Shared/SynthPanelView.swift, using each section's
    // original local coordinate system. Every visible Synth1 parameter keeps
    // its original ID and is driven by OxoSynth2Hooks.
    constexpr float ox=6,oy=34,lx=6,ly=278,mx=6,my=412,ax=324,ay=34,fx=324,fy=118,
                    arx=324,ary=278,ex=548,ey=34,qx=548,qy=118,dx=548,dy=180,cx=548,cy=242,
                    vx=548,vy=304;
    badge(ox+14,oy+36,L"1"); // Leave the oscillator on/off button fixed.
    // Move the OSC1 / Sub row down 4px to align the knobs with Amplifier.
    waves(0,ox,oy,54,44,{0,1,2,3},{0,1,2,3});
    knob(76,L"det",ox,oy,104,40);knob(45,L"FM",ox,oy,146,40);
    label(ox+194,oy+24,L"sub");
    waves(96,ox,oy,216,48,{0,1,2,3},{0,3,1,5});
    knob(95,L"sub",ox,oy,282,40);
    radio(97,ox,oy,242,74,{L"0oct",L"-1oct"},0,true);
    // Leave the original section separators fixed; the Osc 2 controls sit
    // a few pixels lower to give the upper separator breathing room.
    badge(ox+14,oy+98,L"2");
    waves(1,ox,oy,54,102,{1,2,3,4},{1,2,3,4});
    button(7,L"ring",Kind::Toggle,ox,oy,108,98);
    button(6,L"sync",Kind::Toggle,ox,oy,154,98);
    display(9,ox,oy,260,94,32);
    label(ox+260,oy+110,L"key shift");
    button(4,L"track",Kind::Toggle,ox,oy,36,140,52);
    knob(2,L"pitch",ox,oy,104,136);knob(3,L"fine",ox,oy,146,136);
    knob(5,L"mix",ox,oy,238,136);knob(8,L"p/w",ox,oy,282,136);
    button(10,L"m.env",Kind::Toggle,ox,oy,36,184,52);
    knob(12,L"A",ox,oy,104,184);knob(13,L"D",ox,oy,146,184);knob(11,L"amt",ox,oy,188,184);
    button(71,L"dest.",Kind::Cycle,ox,oy,36,220,52);
    radio(71,ox,oy,131,220,{L"osc2",L"FM",L"p/w"},0,true);
    knob(91,L"phase",ox,oy,238,201);knob(72,L"tune",ox,oy,282,201);
    badge(lx+14,ly+30,L"1",57);badge(lx+298,ly+30,L"2",58);
    controls_.push_back({Kind::Wave,42,0,lx+42-13,ly+30-8,26,17,L"",0});
    controls_.push_back({Kind::Wave,47,0,lx+270-13,ly+30-8,26,17,L"",0});
    button(41,L"dst",Kind::Cycle,lx,ly,78,30,32);
    button(46,L"dst",Kind::Cycle,lx,ly,234,30,32);
    knob(43,L"spd",lx,ly,30,62);knob(44,L"amt",lx,ly,76,62);
    knob(48,L"spd",lx,ly,236,62);knob(49,L"amt",lx,ly,282,62);
    label(lx+52,ly+99,L"-sync-");label(lx+260,ly+99,L"-sync-");
    button(67,L"tempo",Kind::Toggle,lx,ly,32,114,56);
    button(68,L"key",Kind::Toggle,lx,ly,84,114,36);
    button(69,L"tempo",Kind::Toggle,lx,ly,236,114,56);
    button(70,L"key",Kind::Toggle,lx,ly,288,114,36);
    std::vector<std::wstring> dests={L"osc2",L"osc1,2",L"filter",L"amp",L"p/w",L"FM",L"pan"};
    radio(41,lx,ly,124,72,dests,1);
    radio(46,lx,ly,188,72,dests,1,true); // replaced below with vertical mirrored LEDs
    controls_.erase(controls_.end()-int(dests.size()),controls_.end());
    radio(46,lx,ly,188,72,dests,1,false,true);
    for(int i=0;i<7;i++) label(lx+156,ly+72+(i-3)*13,dests[size_t(i)].c_str());
    label(mx+32,my+28,L"p.b range"); display(40,mx,my,32,46,30);
    label(mx+82,my+30,L"src1");label(mx+82,my+51,L"src2");
    display(86,mx,my,158,30,120);display(88,mx,my,158,51,120);
    label(mx+228,my+30,L"->");label(mx+228,my+51,L"->");
    display(87,mx,my,298,30,120);display(89,mx,my,298,51,120);
    knob(50,L"sens1",mx,my,400,34,22);knob(51,L"sens2",mx,my,446,34,22);
    knob(25,L"A",ax,ay,20,40);knob(26,L"D",ax,ay,55,40);knob(27,L"S",ax,ay,90,40);
    knob(28,L"R",ax,ay,125,40);knob(29,L"gain",ax,ay,162,40);knob(30,L"vel",ax,ay,198,40);
    knob(15,L"A",fx,fy,20,44);knob(16,L"D",fx,fy,52,44);knob(17,L"S",fx,fy,84,44);
    knob(18,L"R",fx,fy,116,44);knob(21,L"amt",fx,fy,150,44);
    // Align Filter type with the upper Amount knob, shifting its LED list as one group.
    button(14,L"type",Kind::Cycle,fx,fy,196,44,36);
    radio(14,fx,fy,196,96,{L"LP12",L"LP24",L"HP12",L"BP12",L"LPDL"},0);
    // Bottom Filter knobs align with the Oscillator Phase / Tune row.
    knob(19,L"frq",fx,fy,20,117);knob(20,L"res",fx,fy,52,117);
    knob(23,L"sat",fx,fy,84,117);knob(22,L"trk",fx,fy,116,117);
    // Velocity toggle sits immediately above Track, not beside the bottom knob row.
    button(24,L"vel",Kind::Toggle,fx,fy,116,84,36);
    button(59,L"ON",Kind::Toggle,arx,ary,28,30,44);
    button(31,L"type",Kind::Cycle,arx,ary,78,30);
    button(32,L"range",Kind::Cycle,arx,ary,128,30,44);
    radio(31,arx,ary,40,78,{L"updown",L"up",L"down",L"random"},1);
    radio(32,arx,ary,126,78,{L"1oct",L"2oct",L"3oct",L"4oct"},0);
    knob(33,L"beat",arx,ary,190,36);knob(34,L"gate",arx,ary,190,88);
    // Effect uses the same stacked ON/type layout as Delay and Chorus.
    button(77,L"ON",Kind::Toggle,ex,ey,25,31,40);
    display(78,ex,ey,25,53,40); // +2px additional separation from ON.
    knob(79,L"ctl1",ex,ey,108,40);knob(80,L"ctl2",ex,ey,150,40);knob(81,L"level",ex,ey,192,40);
    knob(61,L"freq",qx,qy,24,31,22);knob(62,L"level",qx,qy,66,31,22);
    knob(63,L"Q",qx,qy,108,31,22);knob(60,L"tone",qx,qy,150,31,22);knob(90,L"L-R",qx,qy,192,31,22);
    // Stack the ON switch over its type display, matching the available
    // 58px section height; the free horizontal space gives each FX knob
    // a full, readable label and non-overlapping indicator dots.
    // Leave a visible gap below the section header and between the two rows.
    button(65,L"ON",Kind::Toggle,dx,dy,23,27,40);
    display(82,dx,dy,23,47,40); // Keep type display fixed.
    // Five knobs retain their horizontal spacing; move down 1px.
    knob(35,L"time",dx,dy,68,31,22);knob(83,L"sprd",dx,dy,100,31,22);
    knob(36,L"fdbk",dx,dy,132,31,22);knob(98,L"tone",dx,dy,164,31,22);knob(37,L"d/w",dx,dy,196,31,22);
    button(66,L"ON",Kind::Toggle,cx,cy,23,27,40);
    display(64,cx,cy,23,47,40); // Keep type display fixed.
    knob(52,L"time",cx,cy,68,31,22);knob(53,L"depth",cx,cy,100,31,22);
    knob(54,L"rate",cx,cy,132,31,22);knob(55,L"fdbk",cx,cy,164,31,22);knob(56,L"level",cx,cy,196,31,22);
    radio(38,vx,vy,34,46,{L"poly",L"mono",L"legato"},0);
    display(94,vx,vy,130,38,30);label(vx+130,vy+55,L"poly");
    button(73,L"unison",Kind::Toggle,vx,vy,36,100,56);
    label(vx+153,vy+77,L"portamento");
    knob(39,L"",vx,vy,128,100);
    button(74,L"auto",Kind::Toggle,vx,vy,176,100,46);
    // Match lower Voice control row to the Wheel / MIDI Sens1/Sens2 centres.
    display(93,vx,vy,24,144,26);label(vx+24,vy+161,L"num");
    knob(75,L"det",vx,vy,68,142);knob(92,L"phase",vx,vy,106,142);
    knob(84,L"sprd",vx,vy,144,142);knob(85,L"pitch",vx,vy,182,142);
    knob(99,L"vol",6,484,19,29,26);
}

// SynthModel.applyTheme / setThemeColor: this instance wears it (session),
// and it becomes the palette the next new instance starts with.
void DesktopEditor::setTheme(const themes::Palette& palette,bool fromThemeEditor) {
    theme_=palette;
    for(size_t i=0;i<colors_.size();++i) colors_[i]=rgb(int(theme_[i]));
    if(hooks_.setThemeText) hooks_.setThemeText(hooks_.ctx,themes::StateText(theme_).c_str());
    sharedThemes().remember(theme_);
    if(!fromThemeEditor) refreshThemeEditor();
    staticDirty_=true;
    repaint();
}
// SynthModel.syncTheme: a session restore may bring another palette; one
// without (older session) keeps the current one, now pinned to the session.
void DesktopEditor::syncTheme() {
    const auto restored=hooks_.themeText ? themes::FromStateText(hooks_.themeText(hooks_.ctx)) : std::nullopt;
    if(!restored) {
        if(hooks_.setThemeText) hooks_.setThemeText(hooks_.ctx,themes::StateText(theme_).c_str());
        return;
    }
    if(*restored==theme_) return;
    theme_=*restored;
    for(size_t i=0;i<colors_.size();++i) colors_[i]=rgb(int(theme_[i]));
    refreshThemeEditor();
    staticDirty_=true;
    repaint();
}
// LogoMenu's theme column: factory themes, then the user's (saved, then
// theme files); the active one checked.
void DesktopEditor::appendThemes(HMENU menu,std::vector<themes::Palette>& picks) const {
    std::vector<themes::Named> list=themes::Factory();
    const auto user=sharedThemes().store.UserThemes();
    const auto files=sharedThemes().fileThemes();
    const size_t factoryCount=list.size(), savedEnd=factoryCount+user.size();
    list.insert(list.end(),user.begin(),user.end());
    list.insert(list.end(),files.begin(),files.end());
    bool checked=false;
    for(size_t i=0;i<list.size();++i) {
        if(i==factoryCount || (i==savedEnd && !user.empty())) AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        const bool active=!checked && list[i].palette==theme_;
        checked=checked || active;
        const std::wstring name=toWide(list[i].name.c_str())+(i==0?L" (default)":L"");
        AppendMenuW(menu,MF_STRING|(active?MF_CHECKED:0),UINT_PTR(kThemeCommand+int(picks.size())),name.c_str());
        picks.push_back(list[i].palette);
    }
}
bool DesktopEditor::pickTheme(int command,const std::vector<themes::Palette>& picks) {
    const int index=command-kThemeCommand;
    if(index<0 || index>=int(picks.size())) return false;
    setTheme(picks[size_t(index)]);
    return true;
}

// Drawing has two layers. The STATIC one (panel, sections, labels, knob
// bodies, button faces, LCD backgrounds) only changes with the theme or the
// size: it is rendered once into a bitmap. Every paint blits it, then draws
// the DYNAMIC parts (knob pointers, LEDs, values, waves, badges, LCD texts,
// voice grid, hover, browser), only where the window is invalid.
void DesktopEditor::text(Graphics& g,const std::wstring& s,float x,float y,float w,float h,float size,
                         Color c,bool,bool centred,bool mono) {
    if(s.empty() || w<=2.f || h<=1.f || !textCache_ || !visible(RectF(x,y,w,h))) return;
    const auto& shape=textCache_->get(s,textFontSize(size),w-2.f,mono);
    if(!shape.path) return;
    const float left=centred ? x+(w-shape.ink.Width)*.5f : x+1.f;
    const float top=y+(h-shape.refH)*.5f;
    const GraphicsState saved=g.Save();
    g.SetClip(RectF(x,y,w,h),CombineModeIntersect);
    g.TranslateTransform(left-shape.ink.X,top-shape.refY);
    SolidBrush brush(c);
    g.FillPath(&brush,shape.path.get());
    g.Restore(saved);
}

bool DesktopEditor::visible(const RectF& r) const {
    return r.X<paintClip_.X+paintClip_.Width && paintClip_.X<r.X+r.Width &&
           r.Y<paintClip_.Y+paintClip_.Height && paintClip_.Y<r.Y+r.Height;
}
RectF DesktopEditor::bounds(const Control& c) {
    // Room for the LED / wave glow and the learn frame around a knob.
    return RectF(c.x-5.f,c.y-5.f,c.w+10.f,c.h+10.f);
}
void DesktopEditor::invalidate(const RectF& r) const {
    if(!window_) return;
    const float sx=float(std::max(1,rect.getWidth()))/kDesignWidth;
    const float sy=float(std::max(1,rect.getHeight()))/kDesignHeight;
    invalidateDevice(int(std::floor(r.X*sx))-2,int(std::floor(r.Y*sy))-2,
                     int(std::ceil((r.X+r.Width)*sx))+2,int(std::ceil((r.Y+r.Height)*sy))+2);
}
// Everything showing parameter `id`: its controls, the LCD readout when it
// is the selected one, the voice grid for voice mode / polyphony.
void DesktopEditor::invalidateParam(int id) const {
    for(const auto& c:controls_) if(c.id==id) invalidate(bounds(c));
    if(id==38 || id==94) invalidate(kGridRect);
}
void DesktopEditor::valueChanged(int id) {
    if(id>=0 && id<int(knownValues_.size())) knownValues_[size_t(id)]=value(id);
    invalidateParam(id);
    if(id==typeMenu_) invalidateTypeMenu();
}
// Hover is visual only: redraw the old and the new target, nothing else.
void DesktopEditor::hoverChanged(int control,int chrome) {
    if(control==hoveredControl_ && chrome==hoveredChrome_) return;
    for(const int c:{hoveredControl_,control})
        if(c>=0 && c<int(controls_.size())) invalidate(bounds(controls_[size_t(c)]));
    for(const int c:{hoveredChrome_,chrome}) if(c) invalidate(chromeRect(c));
    hoveredControl_=control;
    hoveredChrome_=chrome;
}

// MIDI learn (SynthControls' Learnable, SynthModel's learn): in learn mode
// every patch control but the ctrl src / assign menus wears a hotspot
// around all its parts (a radio's LEDs, a wave grid): dim border = not
// learned, bright 2 px border = armed, learn-colour fill + CC badge =
// learned. Click arms, double click unlearns; an armed control stays armed
// (the next CC replaces).
void DesktopEditor::buildLearnRects() {
    learnRects_.fill(RectF(0,0,0,0));
    learnOrder_.clear();
    for(const auto& c:controls_) {
        if(c.id<0 || c.id>=kLearnCount || (c.id>=86 && c.id<=89) || c.kind==Kind::Label) continue;
        RectF& r=learnRects_[size_t(c.id)];
        const RectF own(c.x,c.y,c.w,c.h);
        if(r.Width<=0) {r=own;continue;}
        const RectF was=r;
        RectF::Union(r,was,own);
    }
    for(int id=0;id<kLearnCount;id++) {
        RectF& r=learnRects_[size_t(id)];
        if(r.Width<=0) continue;
        r.Inflate(3.f,3.f); // .padding(-3)
        learnOrder_.push_back(id);
    }
    // Drawn larger first, hit smaller first: a control inside a group's
    // box (e.g. beside a radio column) keeps its own hotspot.
    std::stable_sort(learnOrder_.begin(),learnOrder_.end(),[this](int a,int b) {
        const RectF &ra=learnRects_[size_t(a)], &rb=learnRects_[size_t(b)];
        return ra.Width*ra.Height>rb.Width*rb.Height;
    });
}
void DesktopEditor::setLearn(bool on) {
    if(on && browser_) closeBrowser(); // SynthModel.toggleLearn
    midiLearn_=on;
    learnTarget_=-1;
    if(on) {
        if(hooks_.lastCC) lastCcToken_=hooks_.lastCC(hooks_.ctx);
        for(int id=0;id<kLearnCount;id++) learnCC_[size_t(id)]=hooks_.midiCC ? hooks_.midiCC(hooks_.ctx,id) : 0;
    }
    repaint();
}
void DesktopEditor::learnSelect(int id) {
    for(const int r:{learnTarget_,id}) if(r>=0 && r<kLearnCount) invalidate(learnRects_[size_t(r)]);
    learnTarget_=id;
}
int DesktopEditor::learnHit(float x,float y) const {
    for(auto it=learnOrder_.rbegin();it!=learnOrder_.rend();++it)
        if(learnRects_[size_t(*it)].Contains(x,y)) return *it;
    return -1;
}
void DesktopEditor::drawLearn(Graphics& g) {
    static const Color learn=rgb(0x59A6E8); // Theme.learn
    for(const int id:learnOrder_) {
        const RectF& r=learnRects_[size_t(id)];
        if(!visible(r)) continue;
        const int cc=learnCC_[size_t(id)];
        const bool selected=learnTarget_==id;
        if(cc) {
            GraphicsPath box;roundedPath(box,r.X,r.Y,r.Width,r.Height,4.f);
            SolidBrush fillBrush(Color(102,learn.GetR(),learn.GetG(),learn.GetB()));
            g.FillPath(&fillBrush,&box);
        }
        const float width=selected ? 2.f : 1.f; // strokeBorder: inside the box
        roundedOutline(g,Color(selected ? 255 : 153,learn.GetR(),learn.GetG(),learn.GetB()),
                       r.X+width/2,r.Y+width/2,r.Width-width,r.Height-width,4.f-width/2,width);
        if(cc) {
            const std::wstring label=std::to_wstring(cc);
            const float w=6.f+6.2f*float(label.size()), h=13.f;
            const float bx=r.X+(r.Width-w)/2, by=r.Y+(r.Height-h)/2;
            GraphicsPath badge;roundedPath(badge,bx,by,w,h,2.4f);
            SolidBrush badgeBrush(learn);
            g.FillPath(&badgeBrush,&badge);
            roundedOutline(g,Color(191,255,255,255),bx+.5f,by+.5f,w-1.f,h-1.f,2.4f);
            text(g,label,bx,by,w,h,9,rgb(0xFFFFFF),true,true);
        }
    }
}
RectF DesktopEditor::chromeRect(int id) {
    switch(id) {
    case 3: return {420,495,24,20};  case 4: return {449,495,24,20};
    case 5: return {492,488,50,26};  case 6: return {492,522,50,26};
    case 8: return {558,488,186,24}; case 9: return {514,38,84,20};
    case 10: return {604,38,74,20};  case 11: return {430,38,66,20};
    case 12: return {502,38,112,20}; case 13: return {620,38,60,20};
    case 14: return {690,38,64,20};
    default: return {0,0,0,0};
    }
}
// The panel's own chrome buttons (< >, write, menu).
void DesktopEditor::drawChrome(Graphics& g,int id,bool hovered) {
    const auto& p=colors_;
    const RectF r=chromeRect(id);
    const Color face=id==5 ? rgb(0xB81715) : p[kButton];
    darkButton(g,face,r.X,r.Y,r.Width,r.Height,hovered);
    if(id==3 || id==4) {
        text(g,id==3?L"<":L">",r.X+1,r.Y,r.Width-3,r.Height,13,rgb(0xFFFFFF),true,true);
    } else {
        text(g,id==5?L"write":L"menu",r.X,r.Y,r.Width,r.Height,11,rgb(0xFFFFFF),true,true);
    }
}

void DesktopEditor::drawControlStatic(Graphics& g,const Control& c) {
    const auto& p=colors_;
    switch(c.kind) {
    case Kind::Label:
        text(g,c.label,c.x,c.y,c.w,c.h,9.5f,p[kLabel],false,true);
        return;
    case Kind::Knob: {
        const float size=c.w/1.3f;
        const float x=c.x+c.w/2, y=c.y+size*.65f;
        // Theme.knobTicks: label ink at 30% opacity.
        const SolidBrush dots(Color(77,p[kLabel].GetR(),p[kLabel].GetG(),p[kLabel].GetB()));
        for(int i=0;i<11;i++) {
            const float a=(-140+i*28-90)*kPi/180;
            // Five closely-spaced FX knobs have 27px centre spacing.
            // Keep their dot rings distinct without moving the panel geometry.
            const float dotRing=size<=22.f ? size*.65f-2.3f : size*.65f-1.5f;
            g.FillEllipse(&dots,x+std::cos(a)*dotRing-.8f,y+std::sin(a)*dotRing-.8f,1.6f,1.6f);
        }
        const float radius=size*.5f;
        GraphicsPath circle;
        circle.AddEllipse(x-radius,y-radius,size,size);
        PathGradientBrush body(&circle);
        body.SetCenterPoint(PointF(x-radius*.30f,y-radius*.38f));
        body.SetCenterColor(p[kKnobHighlight]);
        INT count=1;
        Color surround[1]={p[kKnob]};
        body.SetSurroundColors(surround,&count);
        g.FillPath(&body,&circle);
        Pen rim(muted(p[kPanel],.5f),1.f); // Theme.knobRim
        g.DrawEllipse(&rim,x-radius,y-radius,size,size);
        text(g,c.label,x-25,y+radius+1,50,12,9.5f,p[kLabel],false,true);
        return;
    }
    case Kind::Toggle:
    case Kind::Cycle:
        darkButton(g,p[kButton],c.x,c.y,c.w,c.h);
        text(g,c.label,c.x+(c.kind==Kind::Toggle?12.f:0.f),c.y,
             c.w-(c.kind==Kind::Toggle?14.f:0.f),c.h,10.5f,rgb(0xE8E8E8),true,true);
        return;
    case Kind::Display: {
        LinearGradientBrush lcd(PointF(c.x,c.y),PointF(c.x,c.y+c.h),p[kDisplayTop],p[kDisplayBottom]);
        GraphicsPath lcdPath;roundedPath(lcdPath,c.x,c.y,c.w,c.h,2.f);
        g.FillPath(&lcd,&lcdPath);
        roundedOutline(g,rgb(0x0B0B0B),c.x,c.y,c.w,c.h,2.f);
        return;
    }
    case Kind::Radio:
        if(c.id!=41 && c.id!=46) {
            const float left=c.id==14 ? 13.f : (c.symbol ? 0.f : 15.f);
            const float width=c.id==14 ? c.w-14.f : c.w-(c.symbol?14.f:16.f);
            text(g,c.label,c.x+left,c.y,width,c.h,9.5f,p[kLabel],false,false);
        }
        return;
    case Kind::Badge:
    case Kind::Wave:
        return; // their face depends on the value: dynamic
    }
}

void DesktopEditor::drawControlDynamic(Graphics& g,const Control& c,bool hovered) {
    const auto& p=colors_;
    switch(c.kind) {
    case Kind::Label:
        return;
    case Kind::Badge: {
        const bool on=(c.id<0 || value(c.id)!=0);
        darkButton(g,on?rgb(0x0F1111):rgb(0x393939),c.x,c.y,c.w,c.h,hovered);
        // Move the four Osc/LFO badge digits down exactly one design pixel.
        text(g,c.label,c.x,c.y+1.f,c.w,c.h-1.f,12,c.id<0?rgb(0xFFFFFF):
             on?rgb(0xFFDA59):rgb(0x777777),true,true);
        return;
    }
    case Kind::Knob: {
        const float size=c.w/1.3f, radius=size*.5f;
        const float x=c.x+c.w/2, y=c.y+size*.65f;
        int low=0,high=127,def=64;
        if(hooks_.paramInfo) hooks_.paramInfo(hooks_.ctx,c.id,&low,&high,&def);
        const float frac=std::clamp((float(value(c.id))-float(low))/float(std::max(1,high-low)),0.f,1.f);
        // SwiftUI uses a short capsule near the rim, not a red line from
        // the knob's centre. Match its -140 to +140 degree travel.
        const float angle=(-140+280*frac-90)*kPi/180;
        const float dx=std::cos(angle), dy=std::sin(angle);
        Pen hand(p[kDial],2.f);
        hand.SetStartCap(LineCapRound);hand.SetEndCap(LineCapRound);
        g.DrawLine(&hand,PointF(x+dx*radius*.18f,y+dy*radius*.18f),
                   PointF(x+dx*radius*.84f,y+dy*radius*.84f));
        return;
    }
    case Kind::Toggle:
    case Kind::Cycle:
        if(hovered) {
            darkButton(g,p[kButton],c.x,c.y,c.w,c.h,true);
            text(g,c.label,c.x+(c.kind==Kind::Toggle?12.f:0.f),c.y,
                 c.w-(c.kind==Kind::Toggle?14.f:0.f),c.h,10.5f,rgb(0xE8E8E8),true,true);
        }
        if(c.kind==Kind::Toggle) {
            const bool on=value(c.id)!=0;
            led(g,on?p[kLed]:muted(p[kLed],.3f),c.x+8,c.y+c.h/2,2.8f,on);
        }
        return;
    case Kind::Display: {
        std::wstring v=formatted(c.id);
        if(c.id==9 || c.id==40) { // 2-digit displays, as in SynthPanelView.swift
            wchar_t out[32];std::swprintf(out,32,L"%02d",value(c.id));v=out;
        }
        text(g,v,c.x+1,c.y+1,c.w-2,c.h-2,11,p[kDisplayText],true,true,true);
        return;
    }
    case Kind::Radio: {
        const bool on=value(c.id)==c.value;
        const bool justLed=(c.id==41 || c.id==46);
        const float ledx=justLed ? c.x+c.w*.5f : c.symbol ? c.x+c.w-7.f : c.x+7.f;
        // All red selector LEDs gain 2px diameter: radius 3.4 -> 4.4.
        led(g,on?p[kRadio]:muted(p[kRadio],.42f),ledx,c.y+c.h/2,4.4f,on);
        return;
    }
    case Kind::Wave:
        drawWave(g,c);
        return;
    }
}

// WaveIcon.path: one shape stroked into (x, y, w, h). Shapes: 0 sine, 1 / 6
// (falling) saw, 2 pulse, 5 square, 3 triangle, 4 noise, 7 S&H, 8 smooth.
static void drawWaveShape(Graphics& g,Pen& pen,int shape,float x,float y,float w,float h) {
    switch(shape) {
        case 0: { // sine
            PointF pts[25];
            for(int i=0;i<25;i++) {
                const float t=i/24.f;
                pts[i]=PointF(x+w*t,y+h*(.5f-.5f*std::sin(2*kPi*t)));
            }
            g.DrawLines(&pen,pts,25);break;
        }
        case 1:case 6: { // saw / falling saw, original two-stroke shape
            PointF pts[]={{x,y+h},{x,y},{x+w,y+h}};
            g.DrawLines(&pen,pts,3);break;
        }
        case 2:case 5: { // pulse (30%) / square (50%)
            const float duty=(shape==2 ? .30f : .50f);
            PointF pts[]={{x,y+h},{x,y},{x+w*duty,y},
                          {x+w*duty,y+h},{x+w,y+h},{x+w,y}};
            g.DrawLines(&pen,pts,6);break;
        }
        case 3: { // triangle
            PointF pts[]={{x,y+h},{x+w*.5f,y},{x+w,y+h}};
            g.DrawLines(&pen,pts,3);break;
        }
        case 4: { // fixed sample of noise; same samples as WaveIcon.noise
            const float ys[]={.5f,.1f,.8f,.3f,.95f,.2f,.6f,0.f,.7f,.4f,.9f,.25f,.55f};
            PointF pts[13];
            for(int i=0;i<13;i++)pts[i]=PointF(x+w*i/12.f,y+h*ys[i]);
            g.DrawLines(&pen,pts,13);break;
        }
        case 7:case 8: { // stepped or smoothly interpolated random LFO
            const float ys[]={.6f,.1f,.8f,.35f,.95f};
            const float step=w/5.f, curve=step*.35f;
            GraphicsPath path;
            path.StartFigure();
            path.AddLine(x,y+h*ys[0],x+step-(shape==8?curve:0),y+h*ys[0]);
            for(int i=1;i<5;i++) {
                const float edge=x+step*i;
                const float prev=y+h*ys[i-1], level=y+h*ys[i];
                if(shape==8) {
                    path.AddBezier(edge-curve,prev,edge,prev,edge,level,edge+curve,level);
                } else path.AddLine(edge,prev,edge,level);
                path.AddLine(edge+(shape==8?curve:0),level,
                             x+step*(i+1)-(shape==8 && i<4?curve:0),level);
            }
            g.DrawPath(&pen,&path);break;
        }
        default:break;
    }
}
void DesktopEditor::drawWave(Graphics& g,const Control& c) {
    const auto& p=colors_;
    const bool on=(value(c.id)==c.value) || (c.id==42||c.id==47);
    // Original WaveCell: FLAT fill (no gradient), 2 px corner radius.
    const Color waveFace=on?p[kDisplayText]:p[kButton];
    // Original WaveCell glows only while selected. Three thin, low-alpha
    // rings add a soft 2px aura without changing button dimensions.
    if(on) {
        const BYTE r=waveFace.GetR(),green=waveFace.GetG(),b=waveFace.GetB();
        roundedOutline(g,Color(20,r,green,b),c.x-2.5f,c.y-2.5f,c.w+5.f,c.h+5.f,4.5f,1.5f);
        roundedOutline(g,Color(35,r,green,b),c.x-1.5f,c.y-1.5f,c.w+3.f,c.h+3.f,3.5f,1.2f);
        roundedOutline(g,Color(55,r,green,b),c.x-.5f,c.y-.5f,c.w+1.f,c.h+1.f,2.5f,1.f);
    }
    roundedFill(g,waveFace,c.x,c.y,c.w,c.h,2.f);
    roundedOutline(g,Color(170,0,0,0),c.x,c.y,c.w,c.h,2.f);
    // Slightly stronger strokes, while preserving the original shape paths.
    Pen pen(on ? rgb(0x101719) : rgb(0xDDDDDD),1.7f);
    pen.SetStartCap(LineCapRound);pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    const float x=c.x+4,y=c.y+3.5f,w=c.w-8,h=c.h-7;
    int shape=c.symbol;
    if(c.id==42 || c.id==47) {
        constexpr int cycleShapes[]={6,3,5,7,8,0};
        shape=cycleShapes[std::clamp(value(c.id),0,5)];
    }
    drawWaveShape(g,pen,shape,x,y,w,h);
}

// Type pick lists (SynthPanelView's TypeMenu): under the display / wave
// button, cells of its width x 17, display colours, Synth1's grids
// (effect type 2 x 5, LFO shapes 2 x 3; delay / chorus type one column),
// offered values only (chorus type 1 / 2 / 4).
static constexpr int kLfoShapeOrder[]={0,1,5,2,3,4}; // SynthPanelView.lfoShapeOrder
static constexpr int kLfoShapeIcon[]={6,3,5,7,8,0};  // value -> drawWaveShape's shape
DesktopEditor::TypeMenu DesktopEditor::typeMenu() const {
    TypeMenu m;
    if(typeMenu_<0) return m;
    const auto c=std::find_if(controls_.begin(),controls_.end(),[&](const Control& k) {
        return k.id==typeMenu_ && (k.kind==Kind::Display || k.kind==Kind::Wave);
    });
    if(c==controls_.end()) return m;
    const bool lfo=typeMenu_==42 || typeMenu_==47;
    const auto& info=s2::Info(typeMenu_);
    for(int k=0;k<=info.max-info.min;k++) {
        const int v=lfo ? kLfoShapeOrder[k] : info.min+k;
        if(s2::Offered(typeMenu_,v)) m.values.push_back(v);
    }
    m.rows=typeMenu_==78 ? 5 : 3;
    m.columns=(int(m.values.size())+m.rows-1)/m.rows;
    m.cellW=c->w;
    m.x=c->x;m.y=c->y+c->h+.5f;
    return m;
}
int DesktopEditor::typeMenuHit(float x,float y) const {
    const TypeMenu m=typeMenu();
    if(m.values.empty() || x<m.x || y<m.y) return -1;
    const int column=int((x-m.x)/m.cellW), row=int((y-m.y)/m.cellH);
    const size_t k=size_t(column*m.rows+row);
    return column<m.columns && row<m.rows && k<m.values.size() ? m.values[k] : -1;
}
void DesktopEditor::invalidateTypeMenu() const {
    const TypeMenu m=typeMenu();
    if(m.values.empty()) return;
    const RectF r=m.rect();
    invalidate(RectF(r.X-8.f,r.Y-6.f,r.Width+16.f,r.Height+16.f)); // + the shadow
}
void DesktopEditor::openTypeMenu(int id) {
    closeTypeMenu();
    typeMenu_=id;
    typeMenuHover_=-1;
    hoverChanged(-1,0);
    invalidateTypeMenu();
}
void DesktopEditor::closeTypeMenu() {
    if(typeMenu_<0) return;
    invalidateTypeMenu();
    typeMenu_=typeMenuHover_=-1;
}
void DesktopEditor::drawTypeMenu(Graphics& g) {
    const TypeMenu m=typeMenu();
    if(m.values.empty()) return;
    const RectF r=m.rect();
    if(!visible(RectF(r.X-8.f,r.Y-6.f,r.Width+16.f,r.Height+16.f))) return;
    const auto& p=colors_;
    // the mac's shadow (black 50 %, radius 6, 3 down): stacked soft rings
    for(int i=6;i>=1;--i) {
        SolidBrush shade(Color(BYTE(10),0,0,0));
        g.FillRectangle(&shade,r.X-float(i),r.Y+3.f-float(i),r.Width+2.f*float(i),r.Height+2.f*float(i));
    }
    LinearGradientBrush face(PointF(r.X,r.Y),PointF(r.X,r.Y+r.Height),p[kDisplayTop],p[kDisplayBottom]);
    g.FillRectangle(&face,r);
    const Color ink=p[kDisplayText];
    const int shown=s2::OfferedStep(typeMenu_,value(typeMenu_),0); // a loaded chorus 3 marks x2
    const bool lfo=typeMenu_==42 || typeMenu_==47;
    Pen cell(Color(89,0,0,0),.5f);
    for(size_t k=0;k<m.values.size();++k) {
        const int v=m.values[k];
        const float x=m.x+float(int(k)/m.rows)*m.cellW, y=m.y+float(int(k)%m.rows)*m.cellH;
        const bool on=v==shown;
        if(on) fill(g,ink,x,y,m.cellW,m.cellH);
        else if(v==typeMenuHover_) fill(g,Color(51,ink.GetR(),ink.GetG(),ink.GetB()),x,y,m.cellW,m.cellH);
        const Color itemInk=on ? p[kDisplayBottom] : ink;
        if(lfo) {
            Pen pen(itemInk,1.5f);
            pen.SetStartCap(LineCapRound);pen.SetEndCap(LineCapRound);pen.SetLineJoin(LineJoinRound);
            drawWaveShape(g,pen,kLfoShapeIcon[std::clamp(v,0,5)],x+5.f,y+4.f,m.cellW-10.f,m.cellH-8.f);
        } else {
            text(g,toWide(hooks_.formatValue ? hooks_.formatValue(hooks_.ctx,typeMenu_,v) : ""),
                 x,y,m.cellW,m.cellH,11,itemInk,true,true,true);
        }
        g.DrawRectangle(&cell,x+.25f,y+.25f,m.cellW-.5f,m.cellH-.5f);
    }
    Pen border(Color(179,0,0,0),1.f);
    g.DrawRectangle(&border,r.X+.5f,r.Y+.5f,r.Width-1.f,r.Height-1.f);
}

void DesktopEditor::drawStatic(Graphics& g) {
    const auto& p=colors_;
    fill(g,p[kPanel],0,0,kDesignWidth,kDesignHeight);
    text(g,L"Synth2",8,5,94,23,20,p[kLabel],true);
    text(g,L"Virtual Analog",84,7,135,20,12,muted(p[kLabel],.75f));
    // SynthPanelView's version box: "V1.1.2(6)  a Synth1 recreation" (the
    // build only when known), from Identity.xcconfig; sized to its text
    // (10 px each side), right edge fixed.
    const int build=std::atoi(OXO_BUILD_NUMBER);
    const std::wstring version=L"V"+toWide(OXO_VERSION)+(build>0 ? L"("+std::to_wstring(build)+L")" : L"")+
        L"  a Synth1 recreation";
    const float ink=textCache_ ? textCache_->get(version,10.8f,400.f,false).ink.Width : 160.f; // text()'s size for 10
    const float boxWidth=std::clamp(ink+20.f,168.f,400.f);
    versionLeft_=761.f-boxWidth;
    fill(g,rgb(0xAD0F0C),versionLeft_,5,boxWidth,20);
    stroke(g,rgb(0x101010),versionLeft_,5,boxWidth,20);
    text(g,version,versionLeft_+3,6,boxWidth-6,18,10,rgb(0xFFFFFF),true,true);
    struct Section {float x,y,w,h;const wchar_t* name;};
    static constexpr Section sections[]={
        {6,34,312,240,L"Oscillators"},{6,278,312,130,L"LFO"},
        {6,412,536,66,L"Wheel / MIDI"},{324,34,218,80,L"Amplifier"},
        {324,118,218,156,L"Filter"},{324,278,218,130,L"Arpeggiator"},
        {548,34,216,80,L"Effect"},{548,118,216,58,L"Equalizer / Pan"},
        {548,180,216,58,L"Tempo Delay"},{548,242,216,58,L"Chorus / Flanger"},
        {548,304,216,174,L"Voice"},
    };
    for(const auto& sec:sections) {
        // Header fill meets the section border exactly, with no one-pixel
        // panel-colour gutter between the title band and its outline.
        fill(g,p[kHeader],sec.x,sec.y,sec.w,16.f);
        stroke(g,muted(p[kHeader],.6f),sec.x,sec.y,sec.w,sec.h);
        text(g,sec.name,sec.x+5,sec.y,sec.w-10,16,12,p[kHeaderText],true);
    }
    Pen div(muted(p[kHeader],.45f),.8f);
    static constexpr float dividers[][4]={{180,56,180,110},{14,115,310,115},{218,121,218,268},{14,197,210,197}};
    for(const auto& a:dividers) g.DrawLine(&div,a[0],a[1],a[2],a[3]);
    for(const auto& c:controls_) drawControlStatic(g,c);
    // Original LCD + write/menu + voice grid geometry from Shared/SynthLibraryViews.swift.
    LinearGradientBrush lcd(PointF(50,484),PointF(50,554),p[kDisplayTop],p[kDisplayBottom]);
    GraphicsPath mainLcd;roundedPath(mainLcd,50,484,432,70,4.f);
    g.FillPath(&lcd,&mainLcd);
    roundedOutline(g,rgb(0x070707),50,484,432,70,4.f,1.5f);
    for(const int id:{3,4,5,6}) drawChrome(g,id,false);
    // Small bottom-right host-resize grip. All drawing scales as one canvas.
    Pen grip(blend(p[kPanel],p[kLabel],.65f),1.f);
    for(int i=0;i<3;i++) {
        const float a=float(i*5);
        g.DrawLine(&grip,752.f+a,557.f,767.f,542.f+a);
    }
}

void DesktopEditor::drawDynamic(Graphics& g) {
    const auto& p=colors_;
    if(visible(kTuningStatusRect))
        text(g,(tuningFlags_ & OXO_TUNING_MTS_CONNECTED) ? L"MTS-ESP connected" : L"Microtuning",
             kTuningStatusRect.X,kTuningStatusRect.Y,kTuningStatusRect.Width,kTuningStatusRect.Height,11,p[kLabel],true,true);
    // The browser covers the whole panel area: only the bottom bar shows.
    for(size_t i=0;i<controls_.size();++i) {
        const auto& c=controls_[i];
        if((browser_ && c.y<kBrowserRect.Y+kBrowserRect.Height) || !visible(bounds(c))) continue;
        drawControlDynamic(g,c,hoveredControl_==int(i));
    }
    if(midiLearn_ && !browser_) drawLearn(g);
    for(const int id:{3,4,5,6})
        if(hoveredChrome_==id) drawChrome(g,id,true);
    if(visible(kLcdRect)) {
        int loadedBank=-1,loadedSlot=-1;
        if(knownRevision_>0 && hooks_.loadedProgram)
            hooks_.loadedProgram(hooks_.ctx,&loadedBank,&loadedSlot);
        loadedBankForPaint_=loadedBank;
        loadedSlotForPaint_=loadedSlot;
        const int prefix=(loadedSlot>=0 ? loadedSlot+1 : 0);
        wchar_t formattedNumber[16];
        if(prefix) std::swprintf(formattedNumber,16,L"%03d: ",prefix);
        else std::wcscpy(formattedNumber,L"---: ");
        text(g,std::wstring(formattedNumber)+patchName(),60,489,330,25,17,rgb(0xDFFAFF),true,false,true);
        std::wstring second=flashText_;
        if(second.empty()) {
            if(loadedBank>=0 && loadedBank<int(banks_.size())) {
                wchar_t num[16];std::swprintf(num,16,L"%02d: ",displayBankNumber(loadedBank));
                second=std::wstring(num)+banks_[size_t(loadedBank)].leaf;
            } else second=knownRevision_>0 ? L"Click here to browse banks" : L"Scanning preset banks...";
        }
        text(g,second,60,526,392,23,13,p[kDisplayText],false,false,true);
    }
    if(!midiLearn_) {
        if(visible(kGridRect)) {
            const uint64_t states=hooks_.voiceStates ? hooks_.voiceStates(hooks_.ctx) : 0;
            // Poly shows the allowed voice count; Mono and Legato show one
            // allocated square. Playing/released voices remain visible in all modes.
            const int allocated=value(38)==0 ? std::clamp(value(94),1,32) : 1;
            constexpr float cell=215.f/16.f;
            // Vertically centre the two-row grid beside the Write/Menu button pair.
            const float left=kGridRect.X,top=kGridRect.Y;
            constexpr float inset=1.75f; // clear gap from the grid lines
            // VoiceGrid (Shared/SynthLibraryViews.swift): white = held, gray =
            // releasing, black = available, empty = past the polyphony; lines =
            // label ink at 12%. Not theme colours.
            static const Color held=rgb(0xFFFFFF),releasing=rgb(0x8C8C8C),available=rgb(0x000000);
            for(int i=0;i<32;i++) {
                const int state=int((states>>(i*2))&3);
                const Color* color=state==2?&held:state==1?&releasing:i<allocated?&available:nullptr;
                if(color) {
                    const float x=left+(i%16)*cell, y=top+(i/16)*cell;
                    fill(g,*color,x+inset,y+inset,cell-2*inset,cell-2*inset);
                }
            }
            // Draw one continuous grid instead of 32 overlapping rectangles.
            Pen grid(Color(31,p[kLabel].GetR(),p[kLabel].GetG(),p[kLabel].GetB()),1.f);
            for(int column=0;column<=16;column++) {
                const float x=left+column*cell+.5f;
                g.DrawLine(&grid,x,top,x,top+2*cell);
            }
            for(int row=0;row<=2;row++) {
                const float y=top+row*cell+.5f;
                g.DrawLine(&grid,left,y,left+16*cell,y);
            }
        }
    } else {
        darkButton(g,rgb(0xA30D0D),558,488,186,24,hoveredChrome_==8);
        text(g,L"Exit MIDI Learn",558,488,186,24,11,rgb(0xFFFFFF),true,true);
        text(g,L"Select a control, then move a MIDI CC",548,518,206,20,9,p[kLabel],true,true);
    }
    if(browser_ && visible(kBrowserRect)) drawBrowser(g);
    drawTypeMenu(g);
    if(press_.active && press_.dragging && visible(dragLabelRect())) {
        // slotDraggable's preview: the label on the display colour
        const RectF r=dragLabelRect();
        GraphicsPath box;roundedPath(box,r.X,r.Y,r.Width,r.Height,2.f);
        SolidBrush face(Color(230,p[themes::kDisplayTop].GetR(),p[themes::kDisplayTop].GetG(),p[themes::kDisplayTop].GetB()));
        g.FillPath(&face,&box);
        text(g,press_.label,r.X+3,r.Y,r.Width-6,r.Height,10.2f,rgb(kLcdText),false,false,true);
    }
    drawBankTip(g);
    drawTuningDialog(g);
}

void DesktopEditor::drawTuningDialog(Graphics& g) {
    const auto& r=kTuningDialogRect;
    if(!tuningDialog_ || !visible(r)) return;
    const auto& p=colors_;
    fill(g,p[kPanel],r.X,r.Y,r.Width,r.Height);
    stroke(g,muted(p[kPanel],.36f),r.X,r.Y,r.Width,r.Height);
    text(g,L"Microtuning",r.X,r.Y+4,r.Width,17,14,p[kLabel],true,true);
    const bool scl=tuningFlags_ & OXO_TUNING_SCL_LOADED, kbm=tuningFlags_ & OXO_TUNING_KBM_LOADED;
    const wchar_t* status=(tuningFlags_ & OXO_TUNING_MTS_CONNECTED) ? L"MTS-ESP connected" :
        scl ? (kbm ? L"Scala scale and keyboard mapping" : L"Scala scale") : L"12-tone equal temperament";
    text(g,status,r.X,r.Y+20,r.Width,15,11,p[kLabel],false,true);
    const std::array<const wchar_t*,6> labels={
        (tuningFlags_ & OXO_TUNING_MTS_AUTO) ? L"Disable MTS-ESP auto-connect" : L"Enable MTS-ESP auto-connect",
        L"Load .scl...", L"Load .kbm...", L"Clear Scala tuning", L"Clear .kbm", L"Close"
    };
    const bool enabled[]={bool(tuningFlags_ & OXO_TUNING_MTS_AVAILABLE),true,scl,scl,kbm,true};
    for(size_t i=0;i<labels.size();++i) {
        const float y=kTuningRowsTop+float(i)*kTuningRowStep;
        const Color color=enabled[i] ? p[kButton] : muted(p[kButton],.65f);
        darkButton(g,color,r.X+28,y,r.Width-56,20,false);
        text(g,labels[i],r.X+28,y,r.Width-56,20,11,enabled[i] ? rgb(0xFFFFFF) : rgb(0xBBBBBB),true,true);
    }
}

void DesktopEditor::closeTuningDialog() {
    tuningDialog_=false;
    invalidate(kTuningDialogRect);
}

void DesktopEditor::tuningClick(float x,float y) {
    const auto& r=kTuningDialogRect;
    if(x<r.X || x>=r.X+r.Width || y<r.Y || y>=r.Y+r.Height) {
        closeTuningDialog();
        return;
    }
    if(x<r.X+28 || x>=r.X+r.Width-28 || y<kTuningRowsTop) return;
    const int row=int((y-kTuningRowsTop)/kTuningRowStep);
    const bool hasScale=tuningFlags_ & OXO_TUNING_SCL_LOADED;
    if(row==0 && (tuningFlags_ & OXO_TUNING_MTS_AVAILABLE) && hooks_.setTuningAutoConnect) {
        hooks_.setTuningAutoConnect(hooks_.ctx,(tuningFlags_ & OXO_TUNING_MTS_AUTO)==0);
    } else if((row==1 || (row==2 && hasScale)) && hooks_.loadTuningFile) {
        const bool mapping=row==2;
        chooseFile(mapping ? FileDialog::ScalaMapping : FileDialog::ScalaScale,[this,mapping](const std::wstring& file) {
            const std::string path=toUtf8(file);
            if(!hooks_.loadTuningFile(hooks_.ctx,path.c_str(),mapping))
                messageBox(mapping ? L"Unable to load this .kbm mapping." : L"Unable to load this .scl scale.",
                           L"Microtuning",MB_ICONWARNING);
        });
    } else if(hooks_.clearTuning && ((row==3 && hasScale) || (row==4 && (tuningFlags_ & OXO_TUNING_KBM_LOADED)))) {
        hooks_.clearTuning(hooks_.ctx,row==4);
    } else if(row==5) closeTuningDialog();
}

void DesktopEditor::refreshBanks() {
    // Even a request to obtain Json() is a blocking scan before revision 1.
    if(knownRevision_<=0 || !hooks_.libraryJSON) return;
    const char* data=hooks_.libraryJSON(hooks_.ctx);
    if(!data) return;
    std::string json=data; // the hooks share one scratch buffer
    // SynthModel.loadLibrary: a zip found in the library was imported
    // ("X.zip imported and moved to the Recycle Bin"), shown 10 s.
    if(const char* notice=hooks_.libraryNotice ? hooks_.libraryNotice(hooks_.ctx) : nullptr; notice && *notice)
        flash(toWide(notice),10000);
    data=json.c_str();
    json::Value root;
    if(!json::Parse(data,root) || !root.IsObject()) return;
    std::vector<Bank> scanned;
    std::string libraryRoot;
    if(const auto* v=root.Find("root"); v && v->IsString()) libraryRoot=v->string;
    if(const auto* list=root.Find("banks"); list && list->type==json::Value::Type::Array) {
        for(const auto& item:list->array) {
            Bank b;
            if(const auto* v=item.Find("name"); v && v->IsString()) b.name=v->string;
            if(const auto* v=item.Find("source"); v && v->IsString()) b.source=v->string;
            if(const auto* v=item.Find("readOnly")) b.readOnly=v->type==json::Value::Type::Bool && v->boolean;
            if(const auto* v=item.Find("slots"); v && v->type==json::Value::Type::Array)
                for(const auto& slot:v->array) b.slots.push_back(slot.IsString() ? slot.string : std::string());
            scanned.push_back(std::move(b));
        }
    }
    // Backend order/indices remain unchanged. Natural sort is UI-only, so
    // the .sy1 slot numbers, host state and bank hook indices are untouched.
    // The browser stays on the bank it shows (SynthModel.loadLibrary keeps
    // currentBank by its id = source).
    const std::string previousSelection = selectedBank_>=0 && selectedBank_<int(banks_.size()) ?
        banks_[size_t(selectedBank_)].source : std::string();
    libraryRoot_=std::move(libraryRoot);
    banks_=std::move(scanned);
    for(auto& b:banks_) { // once per refresh, not per painted row
        b.wideName=toWide(b.name.c_str());
        b.leaf=toWide(s2::BankLeafName(b.name).c_str());
    }
    resetBankTip(); // its bank index may be another bank now
    if(!previousSelection.empty()) {
        selectedBank_=bankBySource(previousSelection);
        if(selectedBank_<0) selectedSlot_=-1;
    }
    bankOrder_.resize(banks_.size());
    std::iota(bankOrder_.begin(),bankOrder_.end(),0);
    std::stable_sort(bankOrder_.begin(),bankOrder_.end(),[this](int a,int b) {
        // The read-only factory bank stays first.
        if(a==0 && banks_[size_t(a)].readOnly) return true;
        if(b==0 && banks_[size_t(b)].readOnly) return false;
        return NaturalLess(banks_[size_t(a)].wideName,banks_[size_t(b)].wideName);
    });
    int loadedBank=-1,loadedSlot=-1;
    if(hooks_.loadedProgram) hooks_.loadedProgram(hooks_.ctx,&loadedBank,&loadedSlot);
    if(selectedBank_==-1 && loadedBank>=0) selectedBank_=loadedBank;
    if(selectedBank_==-1 && !banks_.empty()) selectedBank_=bankOrder_.front();
    if(selectedBank_>=int(banks_.size())) selectedBank_=banks_.empty()?-1:bankOrder_.front();
    if(selectedSlot_<0 && loadedSlot>=0 && selectedBank_==loadedBank) selectedSlot_=loadedSlot;
    // The write dialog never targets the read-only factory bank: out of it
    // (or out of no bank) it opens on the "User" bank, proposed even when
    // the library has none (the write makes it). A writable bank in view
    // stays (the loaded one: written back). As PatchBrowserView.leaveReadOnlyBank.
    if(writing_ && !banks_.empty() && (selectedBank_<0 || banks_[size_t(selectedBank_)].readOnly)) {
        const int user=userBank();
        const int pick=user>=0 ? user : kNewUserBank;
        if(pick!=selectedBank_) {
            selectedBank_=pick;selectedSlot_=-1;
            scrollBankIntoView(pick);
        }
    }
    if(writing_ && selectedSlot_<0 && selectedBank_==kNewUserBank) selectedSlot_=0;
    if(writing_ && selectedSlot_<0 && selectedBank_>=0) {
        const auto& slots=banks_[size_t(selectedBank_)].slots;
        auto it=std::find(slots.begin(),slots.end(),"");
        selectedSlot_=it==slots.end()?0:int(it-slots.begin());
    }
    bankScroll_=std::clamp(bankScroll_,0,std::max(0,bankRowCount()-20));
    repaint();
}
int DesktopEditor::userBank() const {
    for(size_t b=0;b<banks_.size();b++)
        if(!banks_[b].readOnly && banks_[b].name==s2::kUserBankName) return int(b);
    return -1;
}
bool DesktopEditor::offersNewUserBank() const {
    return writing_ && !banks_.empty() && userBank()<0;
}
int DesktopEditor::bankRowCount() const {
    return int(bankOrder_.size())+(offersNewUserBank()?1:0);
}
int DesktopEditor::bankRowOf(int bank) const {
    if(bank==kNewUserBank) return offersNewUserBank() ? int(bankOrder_.size()) : -1;
    const auto it=std::find(bankOrder_.begin(),bankOrder_.end(),bank);
    return it==bankOrder_.end() ? -1 : int(it-bankOrder_.begin());
}
void DesktopEditor::scrollBankIntoView(int bank) {
    const int row=bankRowOf(bank);
    if(row>=0 && (row<bankScroll_ || row>=bankScroll_+20)) bankScroll_=std::max(0,row-19);
}
int DesktopEditor::bankBySource(const std::string& source) const {
    for(size_t i=0;i<banks_.size();i++) if(banks_[i].source==source) return int(i);
    return -1;
}
// The library changed under us (a hook rescanned): take the new list.
void DesktopEditor::adoptLibrary() {
    if(hooks_.libraryRevision) knownRevision_=hooks_.libraryRevision(hooks_.ctx);
    refreshBanks();
}
// A bank's index in the hooks' list as of NOW, -1 = gone: menus, message
// boxes and drags are modal loops in which the timer runs, and a scan
// landing meanwhile renumbers the banks.
int DesktopEditor::bankNow(const std::string& source) {
    if(hooks_.libraryRevision && hooks_.libraryRevision(hooks_.ctx)!=knownRevision_) adoptLibrary();
    return bankBySource(source);
}
// "NNN:name" of a slot (LCD messages, drag label).
std::wstring DesktopEditor::slotText(int bank,int slot) const {
    wchar_t number[8];std::swprintf(number,8,L"%03d:",slot+1);
    return number+toWide(banks_[size_t(bank)].slots[size_t(slot)].c_str());
}
void DesktopEditor::openBrowser(bool writing) {
    browser_=true;writing_=writing;
    bankScroll_=slotScroll_=0;selectedSlot_=-1;
    // SynthModel.openBrowser: opening selects the loaded program's bank (the
    // write dialog: refreshBanks then leaves a read-only one for User).
    int loadedBank=-1,loadedSlot=-1;
    if(knownRevision_>0 && hooks_.loadedProgram) hooks_.loadedProgram(hooks_.ctx,&loadedBank,&loadedSlot);
    if(loadedBank>=0 && loadedBank<int(banks_.size())) selectedBank_=loadedBank;
    else if(selectedBank_==kNewUserBank) selectedBank_=-1;
    // SynthModel.openBrowser: a background rescan on every open (the list
    // in place stays usable; a scan already running is not restarted).
    if(hooks_.startLibraryScan) hooks_.startLibraryScan(hooks_.ctx);
    refreshBanks();
    scrollBankIntoView(selectedBank_); // as the list's scrollTo(currentBank)
    updateEditControl();
    takeKeyFocus();
    repaint();
}
void DesktopEditor::closeBrowser() {
    browser_=writing_=false;
    resetBankTip();
    if(selectedBank_==kNewUserBank) selectedBank_=-1; // the next refresh selects the loaded bank
    releaseKeyFocus(); // before the name field goes
    updateEditControl();
    repaint();
}
int DesktopEditor::bankRowAt(float x,float y) const {
    if(x<7 || x>=196 || y<64 || y>469) return -1;
    const int visual=bankScroll_+int((y-64)/20);
    if(visual>=0 && visual<int(bankOrder_.size())) return bankOrder_[size_t(visual)];
    return visual==int(bankOrder_.size()) && offersNewUserBank() ? kNewUserBank : -1;
}
int DesktopEditor::slotAt(float x,float y) const {
    if(x<204 || x>=760 || y<64 || y>469) return -1;
    int count=-1;
    if(writing_ && selectedBank_==kNewUserBank) count=s2::kBankSlots;
    else if(selectedBank_>=0 && selectedBank_<int(banks_.size())) count=int(banks_[size_t(selectedBank_)].slots.size());
    if(count<=0) return -1;
    const int rows=std::max(1,(count+3)/4);
    const int row=slotScroll_+int((y-64)/20);
    if(row>=rows) return -1; // below a short grid, not the next column
    const int index=std::clamp(int((x-204)/138.5f),0,3)*rows+row;
    return index<count ? index : -1;
}

// Right click in the browser = PatchBrowserView's libraryMenu: a bank =
// Export bank... / Show in Explorer [/ Delete bank...], a patch = Show in
// Explorer [/ Delete]; nothing on read-only banks' deletes, nothing on
// banks the write dialog cannot pick. Elsewhere in the browser: no menu.
bool DesktopEditor::showLibraryMenu(float x,float y,int screenX,int screenY) {
    dismissBankTip();
    if(!browser_ || !kBrowserRect.Contains(x,y)) return false;
    enum {kExport=1,kReveal,kDeleteBank,kDelete};
    // What the menu acts on, taken NOW: the menu and the message boxes
    // answer later (Windows: from modal loops) while the timer still runs,
    // and a background scan landing meanwhile renumbers the banks.
    std::string source,slotFile;
    std::wstring slotLabel; // "NNN:name", for the LCD
    HMENU menu=CreatePopupMenu();
    if(!menu) return true;
    if(const int row=bankRowAt(x,y); row>=0 && row<int(banks_.size())) {
        const Bank& b=banks_[size_t(row)];
        if(!(writing_ && b.readOnly)) {
            source=b.source;
            AppendMenuW(menu,MF_STRING,kExport,L"Export bank...");
            AppendMenuW(menu,MF_STRING,kReveal,kShowInFiles);
            if(!b.readOnly) {
                AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
                AppendMenuW(menu,MF_STRING,kDeleteBank,L"Delete bank...");
            }
        }
    } else if(const int index=slotAt(x,y); index>=0 && selectedBank_!=kNewUserBank) {
        const int b=selectedBank_,s=index;
        if(b>=0 && b<int(banks_.size()) && !banks_[size_t(b)].slots[size_t(s)].empty() && hooks_.slotPath) {
            slotFile=hooks_.slotPath(hooks_.ctx,b,s);
            slotLabel=slotText(b,s);
            AppendMenuW(menu,MF_STRING,kReveal,kShowInFiles);
            if(!banks_[size_t(b)].readOnly) {
                AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
                AppendMenuW(menu,MF_STRING,kDelete,L"Delete");
            }
        }
    }
    popupMenu(menu,screenX,screenY,[this,source,slotFile,slotLabel](int choice) {
        auto bankNow=[this,source] {return this->bankNow(source);};
        switch(choice) {
        case kReveal:
            revealInExplorer(slotFile.empty() ? source : slotFile);
            break;
        case kExport:
            pickFolder(L"Export bank: a folder holding its patches is created in the folder you choose",
                       [this,bankNow](const std::wstring& dir) {
                const int bank=bankNow();
                const std::string made=bank>=0 && hooks_.exportBank ? hooks_.exportBank(hooks_.ctx,bank,toUtf8(dir).c_str()) : "";
                if(made.empty()) messageBox(L"Unable to export this bank.",L"Synth2",MB_ICONWARNING);
                else {
                    flash(L"bank exported as "+std::filesystem::path(toWide(made.c_str())).filename().wstring(),4000);
                    revealInExplorer(made);
                }
            });
            break;
        case kDeleteBank: {
            // DeleteBankDialog
            const int bank=bankNow();
            if(bank<0) break;
            const Bank& b=banks_[size_t(bank)];
            const auto count=std::count_if(b.slots.begin(),b.slots.end(),[](const std::string& s){return !s.empty();});
            const std::wstring name=toWide(b.name.c_str()), leaf=b.leaf; // b may not survive until the answer
            const std::wstring detail=L"\u201C"+name+L"\u201D ("+std::to_wstring(count)+
                (count==1?L" patch":L" patches")+(CanRecycle(std::filesystem::path(toWide(b.source.c_str())))
                    ? L") will be moved to the "+std::wstring(kTrash)+L"."
                    : L") will be deleted: this drive has no "+std::wstring(kTrash)+L". This can't be undone.");
            messageBox(detail,L"Delete bank?",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2,[this,bankNow,leaf](int answer) {
                if(answer!=IDYES) return;
                const int bank=bankNow();
                const int result=bank>=0 && hooks_.deleteBank ? hooks_.deleteBank(hooks_.ctx,bank) : 0;
                if(result==0) messageBox(L"Unable to delete this bank.",L"Synth2",MB_ICONWARNING);
                else flash(L"bank "+leaf+(result==1 ? L" moved to the "+std::wstring(kTrash) : std::wstring(L" deleted")));
                adoptLibrary();
                repaint();
            });
            break;
        }
        case kDelete: {
            // SynthModel.deleteSlot: the .sy1 to the Recycle Bin (PatchManager's
            // rule: deleted where there is none), then a rescan.
            if(slotFile.empty()) break;
            const std::filesystem::path file(toWide(slotFile.c_str()));
            std::error_code ec;
            if(MoveToTrash(file)) flash(slotLabel+L" moved to the "+kTrash);
            else flash(std::filesystem::remove(file,ec) ? slotLabel+L" deleted" : std::wstring(L"delete failed"));
            if(hooks_.rescanLibrary) hooks_.rescanLibrary(hooks_.ctx);
            adoptLibrary();
            break;
        }
        default: break;
        }
        repaint();
    });
    return true;
}
// The bank's number in the list ("NN:"), as the browser shows it.
int DesktopEditor::displayBankNumber(int bank) const {
    const int row=bankRowOf(bank);
    return row>=0 ? row : bank;
}
bool DesktopEditor::isVersionBox(float x,float y) const {
    return x>=versionLeft_ && x<762.f && y>=2.f && y<31.f;
}

void DesktopEditor::drawBrowser(Graphics& g) {
    const auto& p=colors_;
    // As the Mac browser: selected rows = display text colour behind
    // display-bottom ink; other names in Theme.lcdText (empty slots at 30%).
    const Color selectionFill=p[kDisplayText];
    const Color selectionInk=p[kDisplayBottom];
    const Color nameInk=rgb(kLcdText);
    const Color emptyInk=blend(p[kDisplayBottom],nameInk,.3f);
    // Numbering is warm yellow on dark rows and dark gold on pale selections.
    // Keep the bank/preset names in their existing theme colours.
    const Color numberInk=rgb(0xE9D56A);
    const Color selectedNumberInk=rgb(0x816000);
    const float x=6,y=34,w=758,h=444;
    fill(g,p[kPanel],x,y,w,h);
    stroke(g,p[kHeader],x,y,w,h,1.5f);
    fill(g,p[kHeader],x+1,y+1,w-2,27);
    text(g,writing_?L"Write patch":L"Banks",x+7,y+2,135,24,12,p[kHeaderText],true);
    if(writing_) {
        darkButton(g,p[kButton],514,38,84,20,hoveredChrome_==9);
        text(g,L"Write patch",514,38,84,20,10,rgb(0xFFFFFF),true,true);
        darkButton(g,p[kButton],604,38,74,20,hoveredChrome_==10);
        text(g,L"New bank...",604,38,74,20,10,rgb(0xFFFFFF),true,true);
    } else {
        darkButton(g,p[kButton],430,38,66,20,hoveredChrome_==11);
        text(g,L"Import...",430,38,66,20,10,rgb(0xFFFFFF),true,true);
        darkButton(g,p[kButton],502,38,112,20,hoveredChrome_==12);
        text(g,L"Library folder",502,38,112,20,10,rgb(0xFFFFFF),true,true);
        darkButton(g,p[kButton],620,38,60,20,hoveredChrome_==13);
        text(g,L"Refresh",620,38,60,20,10,rgb(0xFFFFFF),true,true);
    }
    darkButton(g,p[kButton],690,38,64,20,hoveredChrome_==14);
    text(g,L"Close",690,38,64,20,10,rgb(0xFFFFFF),true,true);
    fill(g,p[kDisplayBottom],x+1,y+28,190,h-30);
    fill(g,p[kDisplayBottom],x+191,y+28,w-192,h-30);
    stroke(g,p[kHeader],x+190,y+28,1,h-30);
    constexpr float row=20;
    const int visualCount=bankRowCount(); // the banks (+ new User)
    for(int i=0;i<20;i++) {
        const int visual=bankScroll_+i;
        if(visual<0 || visual>=visualCount)break;
        const int bi=visual<int(bankOrder_.size()) ? bankOrder_[size_t(visual)] : kNewUserBank;
        const bool isNewUser=bi==kNewUserBank;
        const float ry=64+row*i;
        if(bi==selectedBank_)fill(g,selectionFill,8,ry,187,19);
        int count=0;
        if(bi>=0)
            for(const auto& slot:banks_[size_t(bi)].slots)if(!slot.empty())++count;
        wchar_t prefix[12];std::swprintf(prefix,12,L"%02d:",visual);
        const Color bankText=bi==selectedBank_?selectionInk:nameInk;
        // the bank to be made has no number yet
        text(g,isNewUser?L"--:":prefix,12,ry,27,18,10.5f,
             bi==selectedBank_?selectedNumberInk:numberInk,false,false,true);
        text(g,isNewUser?toWide(s2::kUserBankName):banks_[size_t(bi)].leaf,
             39,ry,kBankNameW,18,kBankNameSize,bankText,false,false,true);
        text(g,isNewUser?L"new":std::to_wstring(count),164,ry,30,18,10.5f,bankText,false,true,true);
        if(bi>=0 && bi==dropBank_) stroke(g,p[kDisplayText],8.75f,ry+.75f,185.5f,17.5f,1.5f); // copy target
    }
    if(knownRevision_<=0) {
        text(g,L"Scanning preset banks in the background...",204,90,510,30,12,rgb(0xC1DCE0));
        return;
    }
    if(selectedBank_==-1) {
        text(g,L"Select a bank.",204,90,510,30,12,rgb(0xC1DCE0));
        return;
    }
    const bool newUserView=writing_ && selectedBank_==kNewUserBank; // all slots free
    if(!newUserView && (selectedBank_<0 || selectedBank_>=int(banks_.size())))return;
    const int count=newUserView?s2::kBankSlots:int(banks_[size_t(selectedBank_)].slots.size());
    const int rows=std::max(1,(count+3)/4);
    const int loadedPairBank=loadedBankForPaint_;
    const int loadedPairSlot=loadedSlotForPaint_;
    for(int rr=0;rr<20;rr++) {
        const int br=rr+slotScroll_;
        if(br>=rows)break;
        for(int col=0;col<4;col++) {
            const int slotIndex=col*rows+br;
            if(slotIndex>=count)continue;
            const float x0=204.f+float(col)*138.5f;
            const float y0=65.f+float(rr)*20.f;
            const std::string label=newUserView ? std::string() : banks_[size_t(selectedBank_)].slots[size_t(slotIndex)];
            const bool valid=!label.empty();
            const bool selected=writing_ ? slotIndex==selectedSlot_ :
                (valid && selectedBank_==loadedPairBank && slotIndex==loadedPairSlot);
            fill(g,selected?selectionFill:p[kDisplayBottom],x0,y0,136,18);
            wchar_t prefix[16];
            std::swprintf(prefix,16,L"%03d:",slotIndex+1);
            text(g,prefix,x0+3,y0,35,18,10.2f,
                 selected?selectedNumberInk:numberInk,false,false,true);
            text(g,toWide(label.c_str()),x0+39,y0,93,18,10.2f,
                 selected?selectionInk:valid?nameInk:emptyInk,false,false,true);
            if(slotIndex==dropSlot_) roundedOutline(g,p[kDisplayText],x0+.75f,y0+.75f,134.5f,16.5f,2.f,1.5f); // move target
        }
    }
    if(writing_ && selectedBank_>=0 && banks_[size_t(selectedBank_)].readOnly)
        text(g,L"Factory bank is read-only. Choose a user bank.",213,445,490,19,10,rgb(0xE2A3A3));
}

void DesktopEditor::setValueOnce(int id,int v) {
    if(!hooks_.paramInfo || !hooks_.beginEdit || !hooks_.setValue || !hooks_.endEdit) return;
    int low=0,high=127,def=0;
    hooks_.paramInfo(hooks_.ctx,id,&low,&high,&def);
    v=std::clamp(v,low,high);
    const bool changed=v!=value(id); // SynthModel.set: no change, no readout
    hooks_.beginEdit(hooks_.ctx,id);
    hooks_.setValue(hooks_.ctx,id,v);
    hooks_.endEdit(hooks_.ctx,id);
    valueChanged(id);
    if(changed) show(id);
}
void DesktopEditor::cycle(int id,int step) {
    int low=0,high=127,def=0;
    if(hooks_.paramInfo) hooks_.paramInfo(hooks_.ctx,id,&low,&high,&def);
    const int v=value(id)+step;
    setValueOnce(id,v>high?low:v<low?high:v);
}
// < > (SynthModel.step): the next / previous non-empty slot, rolling into
// the neighbouring banks (list order) at the ends.
void DesktopEditor::stepPatch(int direction) {
    if(banks_.empty()) refreshBanks();
    const int n=int(bankOrder_.size());
    if(n==0) return;
    int bank=-1,slot=-1;
    if(knownRevision_>0 && hooks_.loadedProgram) hooks_.loadedProgram(hooks_.ctx,&bank,&slot);
    int row=bankRowOf(bank);
    if(row<0 || row>=n) {
        row=std::clamp(bankRowOf(selectedBank_),0,n-1);
        slot=-1;
    }
    int p=slot>=0 ? slot : direction>0 ? -1 : int(banks_[size_t(bankOrder_[size_t(row)])].slots.size());
    for(int guard=0;guard<n*s2::kBankSlots+1;guard++) {
        const auto& slots=banks_[size_t(bankOrder_[size_t(row)])].slots;
        p+=direction>0?1:-1;
        if(p>=int(slots.size())) {row=(row+1)%n;p=-1;continue;}
        if(p<0) {row=(row-1+n)%n;p=int(banks_[size_t(bankOrder_[size_t(row)])].slots.size());continue;}
        if(!slots[size_t(p)].empty()) {loadSlot(bankOrder_[size_t(row)],p);return;}
    }
}

// The write dialog's Write (its button, Return / Enter, or the bottom bar's
// write clicked again: PatchBrowserView.commitWrite).
void DesktopEditor::commitWrite() {
    if(!browser_ || !writing_) return;
    const bool newUser=selectedBank_==kNewUserBank;
    if(selectedSlot_<0)return;
    if(!newUser && (selectedBank_<0 || selectedBank_>=int(banks_.size()) ||
                    banks_[size_t(selectedBank_)].readOnly))return;
    std::wstring name=patchName();
    if(const auto typed=nameFieldText()) name=*typed;
    // The proposed User bank is made now, by the write (newBank
    // rescans: its index is valid for the write right away).
    int bank=selectedBank_;
    if(newUser && (!hooks_.newBank || (bank=hooks_.newBank(hooks_.ctx,s2::kUserBankName))<0)) {
        messageBox(L"Cannot create the User bank. Check the library folder is writable.",L"Synth2",MB_ICONWARNING);
        return;
    }
    if(hooks_.writeLibraryPatch && hooks_.writeLibraryPatch(hooks_.ctx,bank,selectedSlot_,toUtf8(name).c_str())) {
        const int slot=selectedSlot_;
        closeBrowser();refreshBanks();
        if(bank<int(banks_.size())) { // SynthModel.write
            wchar_t where[24];
            std::swprintf(where,24,L"written to %02d:",displayBankNumber(bank));
            wchar_t number[8];std::swprintf(number,8,L" %03d",slot+1);
            flash(where+banks_[size_t(bank)].leaf+number);
        }
    } else messageBox(L"Cannot write that preset. Check the library folder is writable.",L"Synth2",MB_ICONWARNING);
}

// Keys (SynthModel.browserKey, fed by WM_KEYDOWN and IPlugView::onKeyDown):
// Esc cancels a drag / closes the browser / leaves MIDI learn; with the
// browser open, up / down = previous / next patch (rolling into the
// neighbouring banks, as < >), left / right = the neighbouring column
// (nearest patch), Return / Enter close; in the write dialog Return /
// Enter write. With Ctrl / Alt / Win held, and the arrows with the browser
// closed (as the mac): the host's. False = not ours.
bool DesktopEditor::keyDown(UINT key) {
    if(tuningDialog_ && key==VK_ESCAPE) {closeTuningDialog();return true;}
    dismissBankTip();
    if((GetKeyState(VK_CONTROL)|GetKeyState(VK_MENU)|GetKeyState(VK_LWIN)|GetKeyState(VK_RWIN))&0x8000) return false;
    if(key==VK_ESCAPE) {
        if(typeMenu_>=0) closeTypeMenu();
        else if(press_.active) dragEnd(false);
        else if(browser_) closeBrowser();
        else if(midiLearn_) setLearn(false);
        else return false;
        return true;
    }
    if(!browser_) return false;
    if(key==VK_RETURN) {
        if(writing_) commitWrite(); else closeBrowser();
        return true;
    }
    if(writing_ || (key!=VK_UP && key!=VK_DOWN && key!=VK_LEFT && key!=VK_RIGHT)) return false;
    if(selectedBank_<0 || selectedBank_>=int(banks_.size())) return true;
    const auto& slots=banks_[size_t(selectedBank_)].slots;
    int loadedBank=-1,loadedSlot=-1;
    if(knownRevision_>0 && hooks_.loadedProgram) hooks_.loadedProgram(hooks_.ctx,&loadedBank,&loadedSlot);
    if(loadedBank!=selectedBank_ || loadedSlot<0) { // another bank shown: its first patch
        const auto first=std::find_if(slots.begin(),slots.end(),[](const std::string& s){return !s.empty();});
        if(first!=slots.end()) loadSlot(selectedBank_,int(first-slots.begin()));
        return true;
    }
    if(key==VK_UP || key==VK_DOWN) {stepPatch(key==VK_DOWN?1:-1);return true;}
    const int count=int(slots.size()), rows=std::max(1,(count+3)/4);
    const int col=loadedSlot/rows+(key==VK_RIGHT?1:-1);
    if(col<0 || col*rows>=count) return true;
    const int wanted=col*rows+loadedSlot%rows;
    int best=-1;
    for(int s=col*rows;s<std::min((col+1)*rows,count);s++)
        if(!slots[size_t(s)].empty() && (best<0 || std::abs(s-wanted)<std::abs(best-wanted))) best=s;
    if(best>=0) loadSlot(selectedBank_,best);
    return true;
}
tresult PLUGIN_API DesktopEditor::onKeyDown(char16 key,int16 keyCode,int16 modifiers) {
#if !defined(_WIN32)
    if(modal()) return kResultFalse; // a menu / dialog is open (the host runs on): the keys wait with the panel
#endif
    if(nameFieldKey(key,keyCode,modifiers)) return kResultTrue; // typing in the write dialog's name
    if(modifiers&(kAlternateKey|kCommandKey|kControlKey)) return kResultFalse;
    UINT vk=0;
    switch(keyCode) {
    case KEY_UP: vk=VK_UP;break;       case KEY_DOWN: vk=VK_DOWN;break;
    case KEY_LEFT: vk=VK_LEFT;break;   case KEY_RIGHT: vk=VK_RIGHT;break;
    case KEY_RETURN: case KEY_ENTER: vk=VK_RETURN;break;
    case KEY_ESCAPE: vk=VK_ESCAPE;break;
    default: return kResultFalse;
    }
    return keyDown(vk) ? kResultTrue : kResultFalse;
}
// SynthModel.load: the browser follows the loaded patch.
void DesktopEditor::loadSlot(int bank,int slot) {
    if(!hooks_.loadLibraryPatch || !hooks_.loadLibraryPatch(hooks_.ctx,bank,slot)) return;
    if(bank!=selectedBank_) slotScroll_=0;
    selectedBank_=bank;selectedSlot_=slot;
    scrollBankIntoView(bank);
    const int rows=std::max(1,(int(banks_[size_t(bank)].slots.size())+3)/4), row=slot%rows;
    if(row<slotScroll_) slotScroll_=row; else if(row>=slotScroll_+20) slotScroll_=row-19;
    repaint();
}

void DesktopEditor::browserClick(float x,float y,bool doubleClick) {
    if(y>=37 && y<=61) {
        if(x>=690 && x<760) {closeBrowser();return;}
        if(writing_) {
            if(x>=514 && x<601) {commitWrite();return;}
            if(x>=604 && x<680) {
                // SynthModel.newBank: a uniquely named folder, then write into it.
                if(!hooks_.newBank) return;
                askText(L"New bank",L"Bank name:",L"New Bank",[this](const std::wstring& name) {
                    const int bank=hooks_.newBank(hooks_.ctx,toUtf8(name).c_str());
                    if(bank<0) {
                        messageBox(L"Cannot create that bank. Check the library folder is writable.",
                                   L"Synth2",MB_ICONWARNING);
                        return;
                    }
                    if(hooks_.libraryRevision) knownRevision_=hooks_.libraryRevision(hooks_.ctx);
                    refreshBanks();
                    if(bank<int(banks_.size())) {selectedBank_=bank;selectedSlot_=0;slotScroll_=0;}
                    repaint();
                });
                return;
            }
        } else {
            if(x>=430 && x<498) {POINT p;GetCursorPos(&p);showImportDialog(p.x,p.y);return;}
            if(x>=502 && x<617) {
                if(hooks_.libraryRoot) {
                    auto path=toWide(hooks_.libraryRoot(hooks_.ctx));
                    ShellExecuteW(window_,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
                }
                return;
            }
            if(x>=620 && x<681) {
                if(hooks_.startLibraryScan)hooks_.startLibraryScan(hooks_.ctx);
                else if(hooks_.rescanLibrary)hooks_.rescanLibrary(hooks_.ctx);
                refreshBanks();return;
            }
        }
    }
    if(y<64 || y>469)return;
    if(x>=7 && x<196) {
        const int bank=bankRowAt(x,y);
        if(bank==kNewUserBank ||
           (bank>=0 && bank<int(banks_.size()) && !(writing_ && banks_[size_t(bank)].readOnly))) {
            selectedBank_=bank;selectedSlot_=-1;slotScroll_=0;
            if(bank==kNewUserBank) selectedSlot_=0;
            if(writing_ && bank>=0) {
                const auto& slots=banks_[size_t(bank)].slots;
                auto it=std::find(slots.begin(),slots.end(),"");
                selectedSlot_=it==slots.end()?0:int(it-slots.begin());
            }
        }
        repaint();return;
    }
    {
        if(const int index=slotAt(x,y); index>=0) {
            // A patch may be dragged: its click acts on release (as a tap),
            // unless it turned into a drag. Empty slots act at once.
            const bool patch=selectedBank_>=0 && !banks_[size_t(selectedBank_)].slots[size_t(index)].empty();
            if(doubleClick || !patch) {slotClick(index,doubleClick);return;}
            press_={true,false,selectedBank_,index,banks_[size_t(selectedBank_)].source,{},x,y,
                    slotText(selectedBank_,index)};
            GetCursorPos(&press_.start);
            SetCapture(window_);
        }
    }
}
// A click on a slot of the shown bank: the write dialog picks it, the
// browser loads it (a double click also closes).
void DesktopEditor::slotClick(int index,bool doubleClick) {
    selectedSlot_=index;
    const bool valid=selectedBank_>=0 && selectedBank_<int(banks_.size()) &&
        index<int(banks_[size_t(selectedBank_)].slots.size()) && !banks_[size_t(selectedBank_)].slots[size_t(index)].empty();
    if(!writing_ && valid && hooks_.loadLibraryPatch) {
        hooks_.loadLibraryPatch(hooks_.ctx,selectedBank_,index);
        if(doubleClick)closeBrowser();
    }
    repaint();
}

// Browser drag and drop (PatchBrowserView's SlotDrop / BankDrop), inside
// our own window: a patch dragged onto another slot of its bank MOVES there
// (an occupied one swaps; the files are renamed), onto a bank row COPIES
// into that bank's first free slot ("+" cursor; the browser stays on the
// bank shown). Never into the read-only factory bank (its patches can be
// copied out); no bank drop in the write dialog.
void DesktopEditor::dragMove(float x,float y) {
    if(!press_.active) return;
    if(!press_.dragging) {
        POINT now{};GetCursorPos(&now);
        if(std::abs(now.x-press_.start.x)<GetSystemMetrics(SM_CXDRAG) &&
           std::abs(now.y-press_.start.y)<GetSystemMetrics(SM_CYDRAG)) return;
        press_.dragging=true;
    }
    invalidate(dragLabelRect());
    press_.x=x;press_.y=y;
    int slot=-1,bank=-1,full=-1;
    const bool sameBank=press_.bank==selectedBank_ && press_.bank>=0 && press_.bank<int(banks_.size());
    if(const int s=slotAt(x,y); s>=0 && sameBank && !banks_[size_t(press_.bank)].readOnly) slot=s;
    else if(const int b=bankRowAt(x,y); b>=0 && !writing_ && !banks_[size_t(b)].readOnly) {
        // a full bank refuses the copy: forbidden cursor, said once on entering
        const auto& slots=banks_[size_t(b)].slots;
        if(std::any_of(slots.begin(),slots.end(),[](const std::string& s){return s.empty();})) bank=b;
        else full=b;
    }
    if(full>=0 && full!=dragFullBank_) flash(L"Bank is full (128 patches): cannot add a patch",3000);
    dragFullBank_=full;
    if(slot!=dropSlot_ || bank!=dropBank_) {
        dropSlot_=slot;dropBank_=bank;
        invalidate(kBrowserRect);
    }
    invalidate(dragLabelRect());
    SetCursor(dragCursor());
}
void DesktopEditor::dragEnd(bool drop) {
    if(!press_.active) return;
    const SlotPress press=press_;
    const int toSlot=dropSlot_, toBank=dropBank_;
    press_.active=false;dropSlot_=dropBank_=dragFullBank_=-1;
    if(GetCapture()==window_) ReleaseCapture();
    invalidate(kBrowserRect);
    if(!press.dragging) { // a plain click
        if(drop && press.bank==selectedBank_) slotClick(press.slot,false);
        return;
    }
    if(!drop) return;
    // the indices as of now (a scan may have landed during the drag)
    const int from=bankNow(press.source);
    if(from<0) return;
    if(toSlot>=0 && toSlot!=press.slot) { // SynthModel.movePatch
        if(!hooks_.movePatch || !hooks_.movePatch(hooks_.ctx,from,press.slot,toSlot)) return;
        adoptLibrary();
        wchar_t moved[32];std::swprintf(moved,32,L"moved %03d -> %03d",press.slot+1,toSlot+1);
        flash(moved);
    } else if(toBank>=0 && toBank<int(banks_.size()) && hooks_.copyPatch) { // SynthModel.copyPatch
        const std::string target=banks_[size_t(toBank)].source;
        const int to=bankBySource(target);
        if(to<0) return;
        const std::wstring name=banks_[size_t(to)].leaf;
        const int number=displayBankNumber(to);
        const int s=hooks_.copyPatch(hooks_.ctx,from,press.slot,to);
        adoptLibrary();
        if(s>=0) {
            wchar_t where[48];std::swprintf(where,48,L"copied to %02d:",number);
            wchar_t at[8];std::swprintf(at,8,L" %03d",s+1);
            flash(where+name+at,3000);
        } else flash(s==-1 ? L"Bank is full (128 patches): cannot add a patch" : L"copy failed",s==-1?5000:1500);
    }
}
// The dragged patch's label follows the pointer (the mac's drag preview).
RectF DesktopEditor::dragLabelRect() const {
    return RectF(press_.x+10.f,press_.y+6.f,140.f,18.f);
}
HCURSOR DesktopEditor::dragCursor() {
    if(dropBank_>=0) return copyCursor();
    return LoadCursorW(nullptr,dropSlot_>=0 || dropBank_>=0 ? IDC_ARROW : IDC_NO);
}

void DesktopEditor::bankTipHover(float x,float y) {
    const int bank=browser_ && !press_.active && typeMenu_<0 ? bankRowAt(x,y) : -1;
    if(bank==bankTip_.bank) return; // the same row: the tip stays where it opened
    hideBankTip();
    bankTip_=BankTip{};
    bankTip_.bank=bank;
    if(bank<0 || bank>=int(banks_.size()) || !textCache_) return;
    const Bank& b=banks_[size_t(bank)];
    const bool nested=b.leaf!=b.wideName;
    if(!nested && !textCache_->get(b.leaf,textFontSize(kBankNameSize),kBankNameW-2.f,true).cut) return;
    wchar_t prefix[12];std::swprintf(prefix,12,L"%02d:",displayBankNumber(bank));
    bankTip_.text=prefix+b.wideName;
    bankTip_.x=x;bankTip_.y=y;
    const uint64_t now=GetTickCount64();
    if(now<bankTipWarmUntil_) {bankTip_.shown=true;invalidate(bankTipRect());}
    else bankTip_.dueAt=now+500;
}
void DesktopEditor::hideBankTip() {
    bankTip_.dueAt=0;
    if(!bankTip_.shown) return;
    invalidate(bankTipRect());
    bankTip_.shown=false;
    bankTipWarmUntil_=GetTickCount64()+5000;
}
void DesktopEditor::dismissBankTip() {
    hideBankTip();
    bankTip_.text.clear(); // bank kept: quiet until the pointer leaves the row
}
void DesktopEditor::resetBankTip() {
    hideBankTip();
    bankTip_=BankTip{};
}
// Below-right of the pointer, kept inside the panel (above the pointer
// when there is no room below); the shadow's margin included.
RectF DesktopEditor::bankTipRect() const {
    if(bankTip_.text.empty() || !textCache_) return RectF();
    const float w=textCache_->get(bankTip_.text,textFontSize(kTipTextSize),kDesignWidth,false).ink.Width+2*kTipPad+2;
    const float x=std::max(kTipMargin,std::min(bankTip_.x+10.f,kDesignWidth-w-kTipMargin));
    float y=bankTip_.y+18.f;
    if(y+kTipH>kDesignHeight-kTipMargin) y=bankTip_.y-kTipH-6.f;
    return RectF(x-3.f,std::max(kTipMargin,y)-3.f,w+6.f,kTipH+8.f);
}
// SynthTooltip's bubble: the LCD's colours, a black edge, a soft shadow.
void DesktopEditor::drawBankTip(Graphics& g) {
    if(!bankTip_.shown) return;
    RectF r=bankTipRect();
    if(r.Width<=0 || !visible(r)) return;
    r=RectF(r.X+3.f,r.Y+3.f,r.Width-6.f,kTipH);
    for(int i=3;i>=1;--i) {
        GraphicsPath shade;roundedPath(shade,r.X-float(i)+1.f,r.Y+1.f,r.Width+2.f*float(i)-2.f,r.Height+float(i)+1.f,4.f+float(i));
        SolidBrush brush(Color(BYTE(18*(4-i)),0,0,0));
        g.FillPath(&brush,&shade);
    }
    GraphicsPath box;roundedPath(box,r.X,r.Y,r.Width,r.Height,4.f);
    SolidBrush face(colors_[kDisplayBottom]);
    g.FillPath(&face,&box);
    roundedOutline(g,Color(204,0,0,0),r.X+.5f,r.Y+.5f,r.Width-1.f,r.Height-1.f,4.f);
    text(g,bankTip_.text,r.X+kTipPad-1.f,r.Y,r.Width-2*kTipPad+2.f,r.Height,kTipTextSize,rgb(kLcdText));
}
void DesktopEditor::mouseLeft() {
    hoverChanged(-1,0);
    if(typeMenuHover_>=0) {typeMenuHover_=-1;invalidateTypeMenu();}
    bankTipHover(-1.f,-1.f);
}

// Hover uses the same design-space hit rectangles as clicks. It only
// invalidates the window when the hovered target changes; idle redraws remain off.
void DesktopEditor::updateHover(float x,float y) {
    bankTipHover(x,y);
    if(typeMenu_>=0) { // the open pick list covers the panel (the mac's overlay)
        const int v=typeMenuHit(x,y);
        if(v!=typeMenuHover_) {typeMenuHover_=v;invalidateTypeMenu();}
        hoverChanged(-1,0);
        return;
    }
    int nextControl=-1;
    int nextChrome=0;
    // The browser covers only the central panel. Keep the chrome underneath
    // it (Write, Menu and main LCD) interactive while browsing.
    if(browser_ && x>=6.f && x<764.f && y>=34.f && y<478.f) {
        if(y>=37.f && y<=61.f) {
            if(x>=690.f && x<760.f) nextChrome=14; // Close
            else if(writing_) {
                if(x>=514.f && x<601.f) nextChrome=9; // Write patch
                else if(x>=604.f && x<680.f) nextChrome=10; // New bank
            } else {
                if(x>=430.f && x<498.f) nextChrome=11; // Import
                else if(x>=502.f && x<617.f) nextChrome=12; // Library folder
                else if(x>=620.f && x<681.f) nextChrome=13; // Refresh
            }
        }
    } else {
        if(midiLearn_ && x>=558.f && x<744.f && y>=488.f && y<512.f)
            nextChrome=8; // Exit MIDI Learn
        else if(y>=484.f && y<=554.f) {
            if(x>=492.f && x<542.f) nextChrome=y<518.f ? 5 : y>=522.f ? 6 : 0;
            else if(x>=420.f && x<448.f && y>=495.f && y<515.f) nextChrome=3;
            else if(x>=449.f && x<473.f && y>=495.f && y<515.f) nextChrome=4;
        }
        if(nextChrome==0 && !midiLearn_) { // learn mode: the hotspots take the clicks
            // Match mouseDown's reverse draw order so overlapping hit areas
            // always highlight the control that will receive the click.
            for(size_t i=controls_.size();i>0;--i) {
                const auto& c=controls_[i-1];
                // Highlight clickable buttons only, not waves, LEDs or LCD displays.
                if(c.id<0 || (c.kind!=Kind::Toggle && c.kind!=Kind::Cycle && c.kind!=Kind::Badge)) continue;
                if(x>=c.x && x<c.x+c.w && y>=c.y && y<c.y+c.h) {
                    nextControl=int(i-1);break;
                }
            }
        }
    }
    hoverChanged(nextControl,nextChrome);
}

void DesktopEditor::mouseDown(float x,float y,bool doubleClick) {
    dismissBankTip();
    if(tuningDialog_) {tuningClick(x,y);return;}
    if(typeMenu_>=0) { // a pick, or a click anywhere else closes it
        const int id=typeMenu_, v=typeMenuHit(x,y);
        closeTypeMenu();
        if(v>=0) {setValueOnce(id,v);show(id);}
        return;
    }
    if(x>=kDesignWidth-22.f && y>=kDesignHeight-22.f && !doubleClick) {
        if(!plugFrame)return;
        GetCursorPos(&resizeStartScreen_);
        resizeStartWidth_=rect.getWidth();
        resizeDragging_=true;
        SetCapture(window_);
        return;
    }
    if(x>=kTuningStatusRect.X && x<kTuningStatusRect.X+kTuningStatusRect.Width &&
       y>=kTuningStatusRect.Y && y<kTuningStatusRect.Y+kTuningStatusRect.Height) {
        tuningDialog_=true;
        invalidate(kTuningDialogRect);
        return;
    }
    // The version box opens the project page (SynthPanelView.projectURL).
    if(isVersionBox(x,y)) {
        ShellExecuteW(window_,L"open",kProjectURL,nullptr,nullptr,SW_SHOWNORMAL);
        return;
    }
    // Route to the browser only inside the browser's actual visible bounds.
    // Header controls and the bottom strip keep their normal mouse actions.
    if(browser_ && x>=6.f && x<764.f && y>=34.f && y<478.f) {
        browserClick(x,y,doubleClick);
        return;
    }
    if(midiLearn_ && x>=558.f && x<744.f && y>=488.f && y<512.f) {setLearn(false);return;}
    if(y>=484 && y<=554) {
        if(x>=492 && x<542) {
            // write again while the write dialog is open = its Write (save
            // in place: click, click)
            if(y<518) {if(browser_ && writing_) commitWrite(); else openBrowser(true);return;}
            POINT p;GetCursorPos(&p);showMainMenu(p.x,p.y);return;
        }
        if(x>=420 && x<473 && y<520) {stepPatch(x<448?-1:1);return;}
        if(x>=50 && x<482) {browser_?closeBrowser():openBrowser(false);return;}
    }
    if(y<32 && x<100) {
        POINT p;GetCursorPos(&p);showThemeMenu(p.x,p.y);return;
    }
    // Learn mode: a hotspot takes the click (the controls under it stop
    // taking input); the others (volume, ctrl src / assign menus) still work.
    if(const int id=midiLearn_ ? learnHit(x,y) : -1; id>=0) {
        // A double click clears its CC; the control stays armed (the
        // first click of the pair armed it), like the mac / iPad editor.
        learnSelect(id);
        if(doubleClick) {
            if(learnCC_[size_t(id)] && hooks_.setMidiCC) {
                hooks_.setMidiCC(hooks_.ctx,id,0);
                flash(L"MIDI LEARN: "+toWide(hooks_.paramName ? hooks_.paramName(hooks_.ctx,id) : "")+L" cleared");
            }
            learnCC_[size_t(id)]=0;
            invalidate(learnRects_[size_t(id)]);
        }
        return;
    }
    for(auto it=controls_.rbegin();it!=controls_.rend();++it) {
        const auto& c=*it;
        if(x<c.x || x>=c.x+c.w || y<c.y || y>=c.y+c.h)continue;
        if(c.id<0)continue;
        // WM_LBUTTONDBLCLK is delivered for the SECOND rapid click.
        // Only knobs and non-cycling value displays reset on a double click,
        // exactly as in SwiftUI. Cycle buttons, LEDs, waveform selectors and
        // toggles must treat every fast click as another normal selection.
        const bool doubleTapResets = c.kind==Kind::Knob ||
            (c.kind==Kind::Display && c.id!=64 && c.id!=78 && c.id!=82);
        if(doubleClick && doubleTapResets) {
            int a=0,b=127,d=0;
            if(hooks_.paramInfo) hooks_.paramInfo(hooks_.ctx,c.id,&a,&b,&d);
            setValueOnce(c.id,d);return;
        }
        switch(c.kind) {
        case Kind::Knob:
        case Kind::Display:
            if(c.kind==Kind::Display && (c.id==64 || c.id==78 || c.id==82)) {openTypeMenu(c.id);return;}
            if(c.kind==Kind::Display && c.id>=86 && c.id<=89) {
                POINT screen;GetCursorPos(&screen);
                showParameterMenu(c.id,screen.x,screen.y);return;
            }
            dragId_=c.id;dragStartY_=y;dragStartValue_=value(c.id);
            if(hooks_.beginEdit)hooks_.beginEdit(hooks_.ctx,c.id);
            show(c.id);
            SetCapture(window_);return;
        case Kind::Toggle:
        case Kind::Badge: setValueOnce(c.id,value(c.id)?0:1);return;
        case Kind::Cycle: cycle(c.id,1);return;
        case Kind::Wave:
            if(c.id==42 || c.id==47) openTypeMenu(c.id);
            else setValueOnce(c.id,c.value);
            return;
        case Kind::Radio: setValueOnce(c.id,c.value);return;
        default:return;
        }
    }
}
void DesktopEditor::mouseMove(float x, float y) {
    updateHover(x,y);
    if(press_.active) {dragMove(x,y);return;}
    if(resizeDragging_) {
        POINT current{};GetCursorPos(&current);
        requestWidth(int(std::lround(float(resizeStartWidth_+(current.x-resizeStartScreen_.x))/scale_)));
        return;
    }
    if(dragId_<0)return;
    int low=0,high=127,def=0;
    if(hooks_.paramInfo) hooks_.paramInfo(hooks_.ctx,dragId_,&low,&high,&def);
    const int span=std::max(1,high-low);
    const bool fine=(GetKeyState(VK_SHIFT)&0x8000)!=0;
    const float pixels=(fine?900.f:180.f);
    int newValue=std::clamp(dragStartValue_+int(std::lround((dragStartY_-y)*span/pixels)),low,high);
    if(newValue==value(dragId_)) return;
    if(hooks_.setValue)hooks_.setValue(hooks_.ctx,dragId_,newValue);
    valueChanged(dragId_);
    show(dragId_);
}
void DesktopEditor::mouseUp() {
    if(press_.active) {dragEnd(true);return;}
    if(resizeDragging_) {
        resizeDragging_=false;
        requestedZoomWidth_=-1;
        pendingSizeSave_=-1;
        // Save just once on mouse-up rather than writing on every drag frame.
        saveZoomWidth(zoomWidthOf(rect.getWidth()));
        if(GetCapture()==window_)ReleaseCapture();
        return;
    }
    if(dragId_<0)return;
    if(hooks_.endEdit)hooks_.endEdit(hooks_.ctx,dragId_);
    dragId_=-1;
    if(GetCapture()==window_)ReleaseCapture();
}
// What a wheel event at (x, y) moves: a parameter id, kWheelBanks /
// kWheelSlots (the browser's lists), or -1 (nothing: buttons, the ctrl src
// / assign menus, the vertical LED lists, an open pick list, learn mode).
constexpr int kWheelBanks=-2, kWheelSlots=-3;
int DesktopEditor::wheelTarget(float x,float y) const {
    // Scrolling over the master volume must change volume, not the browser.
    if(browser_ && x>=6.f && x<764.f && y>=34.f && y<478.f) return x<196 ? kWheelBanks : kWheelSlots;
    if(midiLearn_) return -1;
    if(typeMenu_>=0 && typeMenu().rect().Contains(x,y)) return -1; // the mac's WheelShield
    for(auto it=controls_.rbegin();it!=controls_.rend();++it) {
        const auto& c=*it;
        if(c.id<0 || x<c.x || x>c.x+c.w || y<c.y || y>c.y+c.h) continue;
        // Buttons are click-only. Do not change toggles, numbered buttons or
        // cycling buttons when the user scrolls over them.
        if(c.kind==Kind::Toggle || c.kind==Kind::Cycle ||
           c.kind==Kind::Badge || c.kind==Kind::Label) return -1;
        // The MIDI source / assign menus and the vertical LED lists ignore
        // the wheel; everything else steps by one, up = value up, clamped.
        if(c.kind==Kind::Display && c.id>=86 && c.id<=89) return -1;
        if(c.kind==Kind::Radio && c.id!=71 && c.id!=97) return -1;
        return c.id;
    }
    return -1;
}
void DesktopEditor::wheel(int direction,float x,float y) {
    if(direction==0) return;
    dismissBankTip(); // the list moves under it
    // A RUN of wheel events (< kWheelRunMs apart) belongs to what was under
    // the cursor at its first one (the mac's WheelMonitor momentum owner):
    // touchpad / free-spin inertia carries no momentum flag on Windows, so
    // without this its tail moved the next knob under a drifting cursor.
    // Events over anything else are dropped until the run ends.
    const int target=wheelTarget(x,y);
    const uint64_t now=GetTickCount64();
    if(now-wheelLastAt_>=kWheelRunMs) wheelOwner_=target;
    wheelLastAt_=now;
    if(target!=wheelOwner_ || target==-1) return;
    if(target==kWheelBanks) {
        // Wheel input is expressed as rows, not merely the sign of one
        // notch. A standard wheel step now moves eight bank entries.
        const int next=std::clamp(bankScroll_-direction,0,std::max(0,bankRowCount()-20));
        if(next!=bankScroll_) {bankScroll_=next;invalidate(kBrowserRect);}
    } else if(target==kWheelSlots) {
        if(selectedBank_!=kNewUserBank && (selectedBank_<0 || selectedBank_>=int(banks_.size()))) return;
        const int count=selectedBank_==kNewUserBank?s2::kBankSlots:int(banks_[size_t(selectedBank_)].slots.size());
        const int rows=(count+3)/4;
        const int amount=(direction>0?1:-1)*std::max(1,(std::abs(direction)+1)/2);
        const int next=std::clamp(slotScroll_-amount,0,std::max(0,rows-20));
        if(next!=slotScroll_) {slotScroll_=next;invalidate(kBrowserRect);}
    } else {
        // Menu > Invert mouse wheel: value controls only (the lists above
        // scroll like any page of the desktop).
        const bool invert=hooks_.invertWheel && hooks_.invertWheel(hooks_.ctx)!=0;
        const int current=value(target);
        const int next=s2::OfferedStep(target,current,(direction>0)!=invert?1:-1); // skips chorus type 3
        if(next!=current) setValueOnce(target,next);
    }
}

// EngineCore/PatchLibrary.hpp `ImportPayload`: "patches=N", then
// "+<count> <folder>" per bank created, then "!<path>: <reason>" per
// refusal. The old shape was a bare folder list, so a successful import of
// loose .sy1 files, a full Imported bank and an unsupported pick all looked
// like "nothing happened".
struct ImportPayload {
    int patches = 0;
    int banks = 0;
    std::vector<std::string> refused;

    bool Empty() const { return patches == 0 && banks == 0; }
};

inline int LeadingNumber(const std::string& s, size_t from) {
    int n = 0;
    for(size_t i = from; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) n = n * 10 + (s[i] - '0');
    return n;
}

inline ImportPayload ParseImportPayload(const std::string& payload) {
    ImportPayload out;
    size_t at = 0;
    while(at < payload.size()) {
        size_t end = payload.find('\n', at);
        if(end == std::string::npos) end = payload.size();
        const std::string line = payload.substr(at, end - at);
        at = end + 1;
        if(line.rfind("patches=", 0) == 0) out.patches = LeadingNumber(line, 8);
        else if(!line.empty() && line[0] == '+') ++out.banks;
        else if(!line.empty() && line[0] == '!') out.refused.push_back(line.substr(1));
        else if(!line.empty()) ++out.banks; // an older host: a bare folder list
    }
    return out;
}

void DesktopEditor::showImportDialog(int screenX,int screenY) {
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING,1,L"Import .sy1 or ZIP bank...");
    AppendMenuW(menu,MF_STRING,2,L"Import folder...");
    popupMenu(menu,screenX,screenY,[this](int selected) {
        if(!selected || !hooks_.importItems)return;
        auto import=[this](const std::wstring& path) {
            const std::string bytes=toUtf8(path);
            const char* imported=hooks_.importItems(hooks_.ctx,bytes.c_str());
            const ImportPayload out=ParseImportPayload(imported ? imported : "");
            if(out.Empty()) {
                // The reasons matter here: "already in the library" and "no
                // .sy1 inside" need different replies from the user, and the
                // old build said only "No new preset bank was imported".
                std::wstring why=L"Already in the library, not a bank folder / zip / .sy1, or no .sy1 presets inside.";
                if(!out.refused.empty()) why=toWide(out.refused.front().c_str());
                messageBox(L"Nothing was imported.\n\n"+why,L"Synth2",MB_ICONINFORMATION);
            } else {
                std::wstring text=L"imported "+std::to_wstring(out.patches)+
                                  (out.patches==1?L" patch":L" patches")+L" into "+
                                  std::to_wstring(out.banks)+(out.banks==1?L" bank":L" banks");
                if(!out.refused.empty()) text+=L" ("+std::to_wstring(out.refused.size())+L" skipped)";
                flash(text);
            }
            refreshBanks();
            repaint();
        };
        if(selected==1) chooseFile(FileDialog::ImportFile,import);
        else pickFolder(L"Choose a folder containing Synth1 .sy1 presets",import);
    });
}

void DesktopEditor::showFileDialog(bool save) {
    chooseFile(save?FileDialog::SavePatch:FileDialog::OpenPatch,[this,save](const std::wstring& filename) {
        const std::string path=toUtf8(filename);
        if(save) {
            if(hooks_.savePatchFile && !hooks_.savePatchFile(hooks_.ctx,path.c_str()))
                messageBox(L"Unable to save this patch.",L"Synth2",MB_ICONWARNING);
        } else {
            if(hooks_.loadPatchFile && hooks_.loadPatchFile(hooks_.ctx,path.c_str())) {
                knownSerial_=-1;
                refreshBanks();
            } else messageBox(L"Unable to load this .sy1 patch.",L"Synth2",MB_ICONWARNING);
        }
    });
}

// UI sizes: commands 120.. (the logo menu, menu > Select size).
static constexpr int kSizeLevels[]={75,100,125,150,200,250,300};
constexpr int kSizeCommand=120,kSizeCount=int(sizeof(kSizeLevels)/sizeof(kSizeLevels[0]));
void DesktopEditor::appendSizes(HMENU menu,const wchar_t* suffix) const {
    const int current=int(std::lround(100.f*float(rect.getWidth())/(kDesignWidth*scale_)));
    for(int i=0;i<kSizeCount;i++)
        AppendMenuW(menu,MF_STRING|(current==kSizeLevels[i] ? MF_CHECKED : 0),UINT_PTR(kSizeCommand+i),
                    (std::to_wstring(kSizeLevels[i])+L"%"+suffix).c_str());
}
bool DesktopEditor::pickSize(int command) {
    if(command<kSizeCommand || command>=kSizeCommand+kSizeCount) return false;
    requestWidth(int(std::lround(kDesignWidth*kSizeLevels[command-kSizeCommand]/100.f)));
    return true;
}
void DesktopEditor::showThemeMenu(int x,int y) {
    HMENU m=CreatePopupMenu();
    appendSizes(m,L" size");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    std::vector<themes::Palette> picks;
    appendThemes(m,picks);
    popupMenu(m,x,y,[this,picks](int choice) {if(!pickTheme(choice,picks)) pickSize(choice);});
}
void DesktopEditor::requestWidth(int zoomWidth) {
    if(!plugFrame)return;
    requestedZoom_=std::clamp(zoomWidth,kMinWidth,kMaxWidth);
    ViewRect r=sizedRect(deviceWidth(requestedZoom_));
    checkSizeConstraint(&r);
    requestedZoomWidth_=r.getWidth();
    if(plugFrame->resizeView(this,&r)!=kResultOk)
        requestedZoomWidth_=-1;
}
void DesktopEditor::showMainMenu(int x,int y) {
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING,10,L"Initialize patch");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,11,L"Load patch file...");
    AppendMenuW(menu,MF_STRING,12,L"Save patch file...");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,13,midiLearn_?L"Exit MIDI Learn":L"MIDI Learn");
    const bool programChange=hooks_.programChange && hooks_.programChange(hooks_.ctx)!=0;
    AppendMenuW(menu,MF_STRING|(programChange?MF_CHECKED:0),17,L"Program change");
    AppendMenuW(menu,MF_STRING,14,L"All notes off");
    HMENU sizeMenu=CreatePopupMenu(),themeMenu=CreatePopupMenu();
    appendSizes(sizeMenu,L"");
    std::vector<themes::Palette> picks;
    appendThemes(themeMenu,picks);
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_POPUP,UINT_PTR(sizeMenu),L"Select size");
    AppendMenuW(menu,MF_POPUP,UINT_PTR(themeMenu),L"Select theme");
    AppendMenuW(menu,MF_STRING,15,L"Themes...");
    const bool invertWheel=hooks_.invertWheel && hooks_.invertWheel(hooks_.ctx)!=0;
    AppendMenuW(menu,MF_STRING|(invertWheel?MF_CHECKED:0),18,L"Invert mouse wheel");
    // UpdateCheck.enabled: no product slug (forks) = no entry
    if(*OXO_UPDATE_PRODUCT) {
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING|(updateCheck_.Running()?MF_GRAYED:0),16,L"Check for updates...");
    }
    popupMenu(menu,x,y,[this,programChange,invertWheel,picks](int selected) {
        switch(selected) {
            case 10:
                if(hooks_.initializePatch)hooks_.initializePatch(hooks_.ctx);
                break;
            case 11: showFileDialog(false);break;
            case 12: showFileDialog(true);break;
            case 13: setLearn(!midiLearn_);break;
            case 14: if(hooks_.allNotesOff) {hooks_.allNotesOff(hooks_.ctx);flash(L"all notes off");} break;
            case 17: // SynthModel.programChange
                if(hooks_.setProgramChange) {
                    hooks_.setProgramChange(hooks_.ctx,programChange?0:1);
                    flash(programChange?L"program change: off":L"program change: on");
                }
                break;
            case 15: showThemeEditor();break;
            case 18: // SynthModel.invertWheel
                if(hooks_.setInvertWheel) {
                    hooks_.setInvertWheel(hooks_.ctx,invertWheel?0:1);
                    flash(invertWheel?L"invert mouse wheel: off":L"invert mouse wheel: on");
                }
                break;
            case 16: checkForUpdates();break;
            default: if(!pickTheme(selected,picks)) pickSize(selected);break;
        }
        repaint();
    });
}

// SynthModel.checkForUpdates on Windows: the LCD says "Checking…" while
// releases.json comes in the background, then a message box answers (the
// mac's UpdateDialog texts, EditorCore/UpdateCheck.hpp). Closing the
// editor cancels it.
void DesktopEditor::checkForUpdates() {
    const std::string site=OXO_VENDOR_URL;
    if(!window_ || !startUpdateCheck(site+"/releases.json")) return;
    flash(toWide(update::Message({update::Kind::Checking,{},{},{}},update::SiteName(site),"").c_str()),30000);
}
void DesktopEditor::updateArrived() {
    const std::string site=OXO_VENDOR_URL;
    const std::optional<std::string> body=updateCheck_.Take();
    const update::State state=body ? update::Evaluate(*body,OXO_UPDATE_PRODUCT,kUpdatePlatform,OXO_VERSION,
                                                       std::atoi(OXO_BUILD_NUMBER),site)
                                   : update::State{};
    flash({});
    std::wstring text=toWide(update::Message(state,update::SiteName(site),update::Email(OXO_VENDOR_EMAIL)).c_str());
    if(state.kind==update::Kind::Available) {
        text+=L"\n\nOpen the download page?";
        messageBox(text,L"Check for updates",MB_YESNO|MB_ICONINFORMATION,[this,page=toWide(state.page.c_str())](int answer) {
            if(answer==IDYES) ShellExecuteW(window_,L"open",page.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
        });
    } else {
        messageBox(text,L"Check for updates",MB_OK|(state.kind==update::Kind::Latest?MB_ICONINFORMATION:MB_ICONWARNING));
    }
}
void DesktopEditor::showParameterMenu(int id,int x,int y) {
    HMENU menu=CreatePopupMenu();
    std::vector<int> values;
    const int current=value(id);
    // MIDI ctrl source / assign: native popup menus (reliable keyboard and
    // mouse operation inside VST3 hosts) with the mac's items
    // (SynthPanelView.ctrlSrc / ctrlAssign). A check marks the current value
    // (and its CC sub-menu).
    auto add=[&](HMENU target,const std::wstring& name,int v) {
        const UINT flags=MF_STRING|(current==v ? MF_CHECKED : 0);
        AppendMenuW(target,flags,UINT_PTR(2000+values.size()),name.c_str());
        values.push_back(v);
    };
    if(id==86 || id==88) {
        add(menu,L"pitch bend",0xE000);add(menu,L"ch pressure",0xD000);
        for(int base=0;base<128;base+=32) {
            HMENU sub=CreatePopupMenu();
            for(int cc=base;cc<base+32;cc++) add(sub,ctrlSrcLabel(0xB000|cc),0xB000|cc);
            const bool inside=(current>>8)==0xB0 && (current&0xFF)>=base && (current&0xFF)<base+32;
            const std::wstring title=L"CC "+std::to_wstring(base)+L"\u2013"+std::to_wstring(base+31);
            AppendMenuW(menu,MF_POPUP|(inside ? MF_CHECKED : 0),UINT_PTR(sub),title.c_str());
        }
    } else if(id==87 || id==89) {
        add(menu,L"none",-1);
        static const int assigns[]={76,45,95,2,12,13,11,5,8,91,15,16,17,18,19,20,21,23,22,25,26,27,28,29,
            79,80,81,61,62,63,60,90,35,36,37,83,98,52,53,54,55,56,39,75,92,84,85,34,43,44,48,49};
        for(int item:assigns) add(menu,toWide(hooks_.paramName?hooks_.paramName(hooks_.ctx,item):""),item);
    }
    popupMenu(menu,x,y,[this,id,values](int selected) { // the menu is destroyed with its sub-menus
        if(selected>=2000&&selected<2000+int(values.size()))setValueOnce(id,values[size_t(selected-2000)]);
    });
}
void DesktopEditor::tick() {
    sharedThemes().flush(false);
    savePendingSize(false);
    if(hooks_.tuningFlags) {
        const int flags=hooks_.tuningFlags(hooks_.ctx);
        if(flags!=tuningFlags_) {
            tuningFlags_=flags;
            invalidate(kTuningStatusRect);
            if(tuningDialog_) invalidate(kTuningDialogRect);
        }
    }
    if(flashUntil_ && GetTickCount64()>=flashUntil_) flash({});
    if(bankTip_.dueAt && GetTickCount64()>=bankTip_.dueAt) {
        bankTip_.dueAt=0;bankTip_.shown=true;
        invalidate(bankTipRect());
    }
    bool dirty=false;
    if(hooks_.patchSerial) {
        const int serial=hooks_.patchSerial(hooks_.ctx);
        if(serial!=knownSerial_) {
            knownSerial_=serial;syncTheme();dirty=true;
        }
    }
    // Poll even with the browser closed: the first full scan must finish
    // asynchronously, without any synchronous EnsureScanned() on startup.
    if(hooks_.libraryRevision) {
        const int revision=hooks_.libraryRevision(hooks_.ctx);
        if(revision!=knownRevision_) {
            knownRevision_=revision;refreshBanks();dirty=true;
        }
    }
    // SynthModel.incomingCC: every new CC is consumed (none learned while
    // nothing is armed), CC 1..119 only (s2::IsLearnableCC); the control stays armed.
    if(midiLearn_ && hooks_.lastCC) {
        const int token=hooks_.lastCC(hooks_.ctx);
        if(token!=lastCcToken_ && token>0) {
            lastCcToken_=token;
            const int cc=token&127;
            if(learnTarget_>=0 && learnTarget_<kLearnCount && s2::IsLearnableCC(cc) && learnCC_[size_t(learnTarget_)]!=cc && hooks_.setMidiCC) {
                hooks_.setMidiCC(hooks_.ctx,learnTarget_,cc);
                learnCC_[size_t(learnTarget_)]=cc;
                invalidate(learnRects_[size_t(learnTarget_)]);
                flash(L"MIDI LEARN: "+toWide(hooks_.paramName ? hooks_.paramName(hooks_.ctx,learnTarget_) : "")+
                      L" = CC "+std::to_wstring(cc));
            }
        }
    }
    if(dirty) repaint();
    // Host automation / MIDI / patch edits: redraw what shows a changed
    // value (SynthModel polls the same way).
    for(size_t id=0;id<knownValues_.size();++id)
        if(value(int(id))!=knownValues_[id]) valueChanged(int(id));
    if(!midiLearn_ && hooks_.voiceStates) {
        const uint64_t states=hooks_.voiceStates(hooks_.ctx);
        if(states!=knownVoiceStates_) {knownVoiceStates_=states;invalidate(kGridRect);}
    }
}

} // namespace oxo
