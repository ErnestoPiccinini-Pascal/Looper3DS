#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>

#include <cstdio>
#include <malloc.h>
#include <cstring>
#include <cmath>
#include <sys/stat.h>
#include <dirent.h>
#include <string>
#include <vector>
#include <algorithm>

#define SAMPLE_RATE 16360
#define MAX_SECONDS 15

#define ALIGN_PAGE(size) (((size) + 0xFFF) & ~0xFFF)
#define MAX_BUF_SIZE ALIGN_PAGE(MAX_SECONDS * SAMPLE_RATE * 2)

#define NUM_TRACKS 4
#define MAX_VOLUME 120

// Posizione di partenza dei fader: sulla tacca chiara del master.
#define DEFAULT_VOLUME 90

#define NUM_SLOTS 5
#define SAVE_DIR "sdmc:/3ds/looper3ds"
#define SAVE_VERSION 1
#define PATH_SIZE 256
#define MAX_NAME_CHARS 24
#define MAX_NAME_BYTES (MAX_NAME_CHARS * 4 + 1)
#define VISIBLE_FOLDERS 8

// Cartella di lavoro della sessione (si sceglie nella home).
static std::string currentFolder;

// ============================================================
// INDICI UI.T3S
// ============================================================

enum UIImage
{

    IMG_TOP_BG = 0,
    IMG_BOTTOM_BG,

    IMG_SEL_SPEED,
    IMG_SEL_REC,

    IMG_SPEED_CENTRO,
    IMG_SPEED_DX,
    IMG_SPEED_SX,

    IMG_CURSORE,
    IMG_LANCETTA,

    IMG_REC_LED_TOP,
    IMG_REC_LED_BOTTOM,

    IMG_SEL_QUADRATO,
    IMG_SEL_SAVE,

    IMG_HOME_BG,

    IMG_COUNT
};

// ============================================================
// CONTROLLI TOP
// ============================================================

enum ControlType
{

    CONTROL_REC = 0,
    CONTROL_SPEED,
    CONTROL_REV,
    CONTROL_ERS
};

// ============================================================
// TRACK
// ============================================================

typedef struct
{

    int16_t *buffer;

    bool active;

    int16_t peak;

    int volume;

    // 0 = sx
    // 1 = x1
    // 2 = dx
    int speedState;

} Track;

// ============================================================
// GLOBALI
// ============================================================

C2D_SpriteSheet uiSheet = NULL;

ndspWaveBuf masterWave;

// ============================================================
// COORDINATE TOP
// ============================================================

static const float CONTROL_SELECT_X[NUM_TRACKS] = {

    12.0f,
    71.0f,
    132.0f,
    195.0f};

static const float SPEED_SPRITE_X[NUM_TRACKS] = {

    14.0f,
    73.0f,
    134.0f,
    197.0f};

#define SEL_REC_Y 58.0f
#define SEL_SPEED_Y 108.0f
#define SEL_REV_Y 164.0f
#define SEL_ERS_Y 186.0f

#define SPEED_SPRITE_Y 110.0f

#define REC_LED_TOP_Y 50.0f

// ============================================================
// VU
//
// V92:
// VU_PIVOT_Y = 67
//
// V93:
// spostato 7 pixel più in basso.
// ============================================================

#define VU_PIVOT_X 324.0f
#define VU_PIVOT_Y 74.0f

#define VU_CENTER_X 0.97f
#define VU_CENTER_Y 1.0f

#define VU_MIN_ROTATION -18.0f
#define VU_MAX_ROTATION 92.0f

// ============================================================
// BOTTOM
// ============================================================

static const float FADER_X[5] = {

    25.0f,
    87.0f,
    149.0f,
    211.0f,
    273.0f};

static const float BOTTOM_LED_X[NUM_TRACKS] = {

    36.0f,
    98.0f,
    160.0f,
    222.0f};

#define BOTTOM_LED_Y 14.0f

#define FADER_TOP 35
#define FADER_BOTTOM 203

// ============================================================
// TESTO
// ============================================================

void drawText(
    C2D_TextBuf buf,
    const char *string,
    float x,
    float y,
    float scale,
    u32 color)
{

    C2D_Text text;

    C2D_TextParse(
        &text,
        buf,
        string);

    C2D_TextOptimize(
        &text);

    C2D_DrawText(
        &text,
        C2D_WithColor,
        x,
        y,
        0.5f,
        scale,
        scale,
        color);
}

// ============================================================
// IMAGE
// ============================================================

void drawImage(
    int imageIndex,
    float x,
    float y,
    float z = 0.0f)
{

    C2D_Image img =
        C2D_SpriteSheetGetImage(
            uiSheet,
            imageIndex);

    C2D_DrawImageAt(
        img,
        x,
        y,
        z,
        NULL,
        1.0f,
        1.0f);
}

// ============================================================
// PEAK
// ============================================================

int16_t calculate_peak(
    int16_t *buf,
    size_t samples)
{

    int32_t max_v = 0;

    for (
        size_t i = 0;
        i < samples;
        i += 200)
    {

        int32_t v =
            (int32_t)buf[i];

        if (v < 0)
            v = -v;

        if (v > max_v)
            max_v = v;
    }

    if (max_v > 32767)
        max_v = 32767;

    return (int16_t)max_v;
}

// ============================================================
// MIXER
// ============================================================

void update_master_mix(
    Track *tracks,
    int masterVolume,
    int16_t *play_buffer,
    size_t total_samples,
    size_t buf_size)
{

    for (
        size_t i = 0;
        i < total_samples;
        i++)
    {

        int32_t mixed = 0;

        for (
            int t = 0;
            t < NUM_TRACKS;
            t++)
        {

            if (!tracks[t].active)
                continue;

            int32_t sample =
                (int32_t)tracks[t].buffer[i];

            sample =
                (sample *
                 tracks[t].volume) /
                100;

            mixed += sample;
        }

        // Master

        mixed =
            (mixed *
             masterVolume) /
            100;

        // Boost originale

        mixed *= 12;

        // Clipping

        if (mixed > 32767)
            mixed = 32767;

        if (mixed < -32768)
            mixed = -32768;

        play_buffer[i] =
            (int16_t)mixed;
    }

    DSP_FlushDataCache(
        play_buffer,
        buf_size);
}

// ============================================================
// NDSP
// ============================================================

void update_ndsp(
    int16_t *play_buffer,
    size_t total_samples)
{

    ndspChnReset(0);

    ndspChnSetRate(
        0,
        (float)SAMPLE_RATE);

    ndspChnSetFormat(
        0,
        NDSP_FORMAT_MONO_PCM16);

    memset(
        &masterWave,
        0,
        sizeof(masterWave));

    masterWave.data_vaddr =
        play_buffer;

    masterWave.nsamples =
        total_samples;

    masterWave.looping =
        true;

    DSP_FlushDataCache(
        play_buffer,
        total_samples * sizeof(int16_t));

    ndspChnWaveBufAdd(
        0,
        &masterWave);
}

// ============================================================
// VOLUME -> Y
// ============================================================

float volumeToY(
    int volume)
{

    if (volume < 0)
        volume = 0;

    if (volume > MAX_VOLUME)
        volume = MAX_VOLUME;

    float amount =
        (float)volume /
        (float)MAX_VOLUME;

    return (float)FADER_BOTTOM -
           amount *
               (FADER_BOTTOM -
                FADER_TOP);
}

// ============================================================
// Y -> VOLUME
// ============================================================

int yToVolume(
    int y)
{

    if (y < FADER_TOP)
        y = FADER_TOP;

    if (y > FADER_BOTTOM)
        y = FADER_BOTTOM;

    float amount =
        (FADER_BOTTOM -
         y) /
        (float)(FADER_BOTTOM -
                FADER_TOP);

    int volume =
        (int)(amount *
              MAX_VOLUME);

    if (volume < 0)
        volume = 0;

    if (volume > MAX_VOLUME)
        volume = MAX_VOLUME;

    return volume;
}

// ============================================================
// TOUCH FADER
// ============================================================

int findTouchedFader(
    int px,
    int py)
{

    if (
        py < FADER_TOP - 15 ||
        py > FADER_BOTTOM + 15)
    {

        return -1;
    }

    for (
        int i = 0;
        i < 5;
        i++)
    {

        if (
            px >= FADER_X[i] - 24 &&
            px <= FADER_X[i] + 24)
        {

            return i;
        }
    }

    return -1;
}

// ============================================================
// VU
// ============================================================

float calculateVU(
    Track *tracks,
    int masterVolume,
    size_t samplePosition,
    size_t totalSamples)
{

    if (totalSamples == 0)
        return 0.0f;

    samplePosition %=
        totalSamples;

    int32_t maxLevel =
        0;

    for (
        size_t offset = 0;
        offset < 128;
        offset += 4)
    {

        size_t pos =
            (samplePosition +
             offset) %
            totalSamples;

        int32_t mixed =
            0;

        for (
            int t = 0;
            t < NUM_TRACKS;
            t++)
        {

            if (!tracks[t].active)
                continue;

            int32_t sample =
                tracks[t].buffer[pos];

            sample =
                (sample *
                 tracks[t].volume) /
                100;

            mixed += sample;
        }

        mixed =
            (mixed *
             masterVolume) /
            100;

        mixed *= 12;

        if (mixed > 32767)
            mixed = 32767;

        if (mixed < -32768)
            mixed = -32768;

        if (mixed < 0)
            mixed = -mixed;

        if (mixed > maxLevel)
            maxLevel = mixed;
    }

    float level =
        (float)maxLevel /
        32767.0f;

    if (level > 1.0f)
        level = 1.0f;

    return level;
}

// ============================================================
// LANCETTA
// ============================================================

void drawNeedle(
    float vu)
{

    if (vu < 0.0f)
        vu = 0.0f;

    if (vu > 1.0f)
        vu = 1.0f;

    C2D_Sprite needle;

    C2D_SpriteFromSheet(
        &needle,
        uiSheet,
        IMG_LANCETTA);

    C2D_SpriteSetCenter(
        &needle,
        VU_CENTER_X,
        VU_CENTER_Y);

    C2D_SpriteSetPos(
        &needle,
        VU_PIVOT_X,
        VU_PIVOT_Y);

    float rotation =
        VU_MIN_ROTATION +
        vu *
            (VU_MAX_ROTATION -
             VU_MIN_ROTATION);

    C2D_SpriteRotateDegrees(
        &needle,
        rotation);

    C2D_DrawSprite(
        &needle);
}

// ============================================================
// SPEED
// ============================================================

void drawTrackSpeed(
    Track *tracks,
    int track)
{

    int sprite =
        IMG_SPEED_CENTRO;

    if (
        tracks[track].speedState == 0)
    {

        sprite =
            IMG_SPEED_SX;
    }

    else if (
        tracks[track].speedState == 2)
    {

        sprite =
            IMG_SPEED_DX;
    }

    drawImage(
        sprite,
        SPEED_SPRITE_X[track],
        SPEED_SPRITE_Y,
        0.3f);
}

// ============================================================
// TOP SELECTION
// ============================================================

void drawTopSelection(
    int selectedTrack,
    ControlType selectedControl)
{

    float x =
        CONTROL_SELECT_X[selectedTrack];

    switch (
        selectedControl)
    {

    case CONTROL_REC:

        drawImage(
            IMG_SEL_REC,
            x,
            SEL_REC_Y,
            0.8f);

        break;

    case CONTROL_SPEED:

        drawImage(
            IMG_SEL_SPEED,
            x,
            SEL_SPEED_Y,
            0.8f);

        break;

    case CONTROL_REV:

        drawImage(
            IMG_SEL_QUADRATO,
            x,
            SEL_REV_Y,
            0.8f);

        break;

    case CONTROL_ERS:

        drawImage(
            IMG_SEL_QUADRATO,
            x,
            SEL_ERS_Y,
            0.8f);

        break;
    }
}

// ============================================================
// TOP
// ============================================================

void drawTop(
    Track *tracks,

    int selectedTrack,
    ControlType selectedControl,

    bool isRecording,
    int recordingTrack,

    float vu,
    bool showSelection)
{

    drawImage(
        IMG_TOP_BG,
        0,
        0,
        0.0f);

    // SPEED

    for (
        int i = 0;
        i < NUM_TRACKS;
        i++)
    {

        drawTrackSpeed(
            tracks,
            i);
    }

    // LED TOP:
    // solamente durante la registrazione.

    if (
        isRecording &&
        recordingTrack >= 0)
    {

        drawImage(
            IMG_REC_LED_TOP,

            CONTROL_SELECT_X[recordingTrack] + 24.0f,

            REC_LED_TOP_Y,

            0.9f);
    }

    // Selezione

    if (showSelection)
    {
        drawTopSelection(
            selectedTrack,
            selectedControl);
    }

    // VU

    drawNeedle(
        vu);
}

// ============================================================
// BOTTOM
// ============================================================

void drawBottom(
    Track *tracks,

    int masterVolume,

    bool isRecording,
    int recordingTrack)
{

    drawImage(
        IMG_BOTTOM_BG,
        0,
        0,
        0.0f);

    // ========================================================
    // FADER 1-4
    // ========================================================

    for (
        int i = 0;
        i < NUM_TRACKS;
        i++)
    {

        float y =
            volumeToY(
                tracks[i].volume);

        drawImage(
            IMG_CURSORE,

            FADER_X[i] -
                10.5f,

            y -
                6.0f,

            0.6f);
    }

    // ========================================================
    // MASTER
    // ========================================================

    float masterY =
        volumeToY(
            masterVolume);

    drawImage(
        IMG_CURSORE,

        FADER_X[4] -
            10.5f,

        masterY -
            6.0f,

        0.6f);

    // ========================================================
    // LED
    //
    // acceso se active oppure se sta registrando.
    // ========================================================

    for (
        int i = 0;
        i < NUM_TRACKS;
        i++)
    {

        bool ledOn =
            tracks[i].active ||
            (isRecording &&
             recordingTrack == i);

        if (
            ledOn)
        {

            drawImage(
                IMG_REC_LED_BOTTOM,

                BOTTOM_LED_X[i] -
                    5.0f,

                BOTTOM_LED_Y -
                    5.0f,

                0.9f);
        }
    }
}

// ============================================================
// SALVATAGGIO
//
// File .lps: intestazione + campioni PCM16 delle tracce attive.
// ============================================================

typedef struct
{
    int32_t active;
    int32_t volume;
    int32_t speedState;
} SavedTrack;

typedef struct
{
    char magic[4];
    uint32_t version;
    uint32_t sampleRate;
    uint32_t totalSamples;
    int32_t masterVolume;
    SavedTrack tracks[NUM_TRACKS];
} SaveHeader;

// Dove si trova il cursore nel pannello File.
enum FileFocus
{
    FOCUS_TRACKS = 0,
    FOCUS_ICONS,
    FOCUS_SLOTS
};

enum FileAction
{
    FILE_SAVE = 0,
    FILE_NEW,
    FILE_OPEN
};

void slotPath(
    char *path,
    size_t size,
    int slot,
    const char *extension)
{
    snprintf(path, size, SAVE_DIR "/%s/loop%d.%s", currentFolder.c_str(), slot + 1, extension);
}

bool slotExists(int slot)
{
    char path[PATH_SIZE];
    slotPath(path, sizeof(path), slot, "lps");

    struct stat info;
    return stat(path, &info) == 0;
}

bool saveLoop(
    int slot,
    Track *tracks,
    int masterVolume,
    size_t total_samples)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir(SAVE_DIR, 0777);
    mkdir((std::string(SAVE_DIR "/") + currentFolder).c_str(), 0777);

    // Scrive prima un file temporaneo: se qualcosa va storto
    // il salvataggio precedente resta intatto.

    char tmpPath[PATH_SIZE];
    char path[PATH_SIZE];
    slotPath(tmpPath, sizeof(tmpPath), slot, "tmp");
    slotPath(path, sizeof(path), slot, "lps");

    FILE *file = fopen(tmpPath, "wb");

    if (!file)
        return false;

    SaveHeader header;
    memset(&header, 0, sizeof(header));
    memcpy(header.magic, "LP3D", 4);
    header.version = SAVE_VERSION;
    header.sampleRate = SAMPLE_RATE;
    header.totalSamples = total_samples;
    header.masterVolume = masterVolume;

    for (int t = 0; t < NUM_TRACKS; t++)
    {
        header.tracks[t].active = tracks[t].active;
        header.tracks[t].volume = tracks[t].volume;
        header.tracks[t].speedState = tracks[t].speedState;
    }

    bool ok = fwrite(&header, sizeof(header), 1, file) == 1;

    for (int t = 0; t < NUM_TRACKS && ok; t++)
    {
        if (tracks[t].active)
        {
            ok = fwrite(tracks[t].buffer, sizeof(int16_t), total_samples, file) == total_samples;
        }
    }

    if (fclose(file) != 0)
        ok = false;

    if (ok)
    {
        remove(path);
        ok = rename(tmpPath, path) == 0;
    }
    else
    {
        remove(tmpPath);
    }

    return ok;
}

int clampValue(int value, int low, int high)
{
    if (value < low)
        return low;

    if (value > high)
        return high;

    return value;
}

bool loadLoop(
    int slot,
    Track *tracks,
    int *masterVolume,
    size_t *total_samples,
    size_t max_bytes)
{
    char path[PATH_SIZE];
    slotPath(path, sizeof(path), slot, "lps");

    FILE *file = fopen(path, "rb");

    if (!file)
        return false;

    // Controlla tutto PRIMA di toccare le tracce in memoria.

    SaveHeader header;

    bool ok =
        fread(&header, sizeof(header), 1, file) == 1 &&
        memcmp(header.magic, "LP3D", 4) == 0 &&
        header.version == SAVE_VERSION &&
        header.sampleRate == SAMPLE_RATE &&
        header.totalSamples > 0 &&
        header.totalSamples <= max_bytes / sizeof(int16_t);

    if (ok)
    {
        long expected = sizeof(header);

        for (int t = 0; t < NUM_TRACKS; t++)
        {
            if (header.tracks[t].active)
                expected += header.totalSamples * sizeof(int16_t);
        }

        ok =
            fseek(file, 0, SEEK_END) == 0 &&
            ftell(file) == expected &&
            fseek(file, sizeof(header), SEEK_SET) == 0;
    }

    if (!ok)
    {
        fclose(file);
        return false;
    }

    // Ferma il playback prima di cambiare i dati.
    ndspChnWaveBufClear(0);

    for (int t = 0; t < NUM_TRACKS; t++)
    {
        memset(tracks[t].buffer, 0, MAX_BUF_SIZE);

        tracks[t].active = header.tracks[t].active != 0;
        tracks[t].volume = clampValue(header.tracks[t].volume, 0, MAX_VOLUME);
        tracks[t].speedState = clampValue(header.tracks[t].speedState, 0, 2);
        tracks[t].peak = 0;

        if (tracks[t].active)
        {
            if (fread(tracks[t].buffer, sizeof(int16_t), header.totalSamples, file) != header.totalSamples)
            {
                // Errore di lettura: la traccia resta vuota.
                memset(tracks[t].buffer, 0, MAX_BUF_SIZE);
                tracks[t].active = false;
            }
            else
            {
                tracks[t].peak = calculate_peak(tracks[t].buffer, header.totalSamples);
            }
        }
    }

    fclose(file);

    *masterVolume = clampValue(header.masterVolume, 0, MAX_VOLUME);
    *total_samples = header.totalSamples;

    return true;
}

// ============================================================
// PANNELLO FILE (schermo superiore)
// ============================================================

void drawFilePanel(
    FileFocus focus,
    int action,
    int slot,
    bool waitingConfirm,
    const bool *slotUsed)
{
    // Pallino accanto agli slot che contengono un salvataggio.
    for (int i = 0; i < NUM_SLOTS; i++)
    {
        if (slotUsed[i])
        {
            C2D_DrawRectSolid(
                366.0f, 135.0f + i * 12.2f, 0.5f,
                3.0f, 3.0f,
                C2D_Color32(235, 220, 180, 255));
        }
    }

    if (focus == FOCUS_TRACKS)
        return;

    drawImage(IMG_SEL_SAVE, 285.0f, 113.0f + action * 22.0f, 0.8f);

    if (focus == FOCUS_SLOTS)
    {
        C2D_DrawRectSolid(
            321.0f, 132.0f + slot * 12.2f, 0.4f,
            51.0f, 11.0f,
            C2D_Color32(255, 220, 120, 90));
    }

    // LED acceso: premere di nuovo A per confermare.
    if (waitingConfirm)
    {
        drawImage(IMG_REC_LED_TOP, 291.0f, 182.0f, 0.9f);
    }
}

// ============================================================
// CARTELLE
// ============================================================

bool isFolder(const std::string &name)
{
    struct stat info;

    return
        stat((std::string(SAVE_DIR "/") + name).c_str(), &info) == 0 &&
        S_ISDIR(info.st_mode);
}

std::vector<std::string> listFolders()
{
    std::vector<std::string> folders;

    DIR *dir = opendir(SAVE_DIR);

    if (!dir)
        return folders;

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL)
    {
        if (entry->d_name[0] != '.' && isFolder(entry->d_name))
            folders.push_back(entry->d_name);
    }

    closedir(dir);

    std::sort(folders.begin(), folders.end());

    return folders;
}

// Toglie i caratteri non ammessi nei nomi sulla SD.
std::string cleanName(const char *input)
{
    std::string name;

    for (const char *c = input; *c; c++)
    {
        if ((unsigned char)*c < 32 || strchr("\\/:*?\"<>|", *c))
            name += '_';
        else
            name += *c;
    }

    // Niente spazi o punti all'inizio, né alla fine.
    size_t first = name.find_first_not_of(" .");

    if (first == std::string::npos)
        return "";

    size_t last = name.find_last_not_of(" .");

    return name.substr(first, last - first + 1);
}

// Primo nome set_loopN ancora libero.
std::string defaultFolderName()
{
    for (int i = 1;; i++)
    {
        char name[32];
        snprintf(name, sizeof(name), "set_loop%d", i);

        struct stat info;

        if (stat((std::string(SAVE_DIR "/") + name).c_str(), &info) != 0)
            return name;
    }
}

// Apre la tastiera e crea la cartella.
// Ritorna il nome, oppure "" se annullato o in caso di errore.
std::string createFolder()
{
    char input[MAX_NAME_BYTES] = "";

    SwkbdState keyboard;
    swkbdInit(&keyboard, SWKBD_TYPE_WESTERN, 2, MAX_NAME_CHARS);
    swkbdSetHintText(&keyboard, "Nome cartella (vuoto = automatico)");

    if (swkbdInputText(&keyboard, input, sizeof(input)) != SWKBD_BUTTON_CONFIRM)
        return "";

    std::string name = cleanName(input);

    if (name.empty())
        name = defaultFolderName();

    mkdir("sdmc:/3ds", 0777);
    mkdir(SAVE_DIR, 0777);
    mkdir((std::string(SAVE_DIR "/") + name).c_str(), 0777);

    return isFolder(name) ? name : "";
}

// ============================================================
// MAIN
// ============================================================

int main()
{

    // ========================================================
    // GRAFICA
    // ========================================================

    gfxInitDefault();

    romfsInit();

    if (
        !C3D_Init(
            C3D_DEFAULT_CMDBUF_SIZE))
    {

        romfsExit();
        gfxExit();

        return 1;
    }

    if (
        !C2D_Init(
            C2D_DEFAULT_MAX_OBJECTS))
    {

        C3D_Fini();
        romfsExit();
        gfxExit();

        return 1;
    }

    C2D_Prepare();

    C3D_RenderTarget *top =
        C2D_CreateScreenTarget(
            GFX_TOP,
            GFX_LEFT);

    C3D_RenderTarget *bottom =
        C2D_CreateScreenTarget(
            GFX_BOTTOM,
            GFX_LEFT);

    C2D_TextBuf textBuf =
        C2D_TextBufNew(
            2048);

    // ========================================================
    // SPRITESHEET
    // ========================================================

    uiSheet =
        C2D_SpriteSheetLoad(
            "romfs:/gfx/ui.t3x");

    if (
        !uiSheet ||
        C2D_SpriteSheetCount(
            uiSheet) <
            IMG_COUNT)
    {

        if (uiSheet)
            C2D_SpriteSheetFree(
                uiSheet);

        C2D_TextBufDelete(
            textBuf);

        C2D_Fini();
        C3D_Fini();

        romfsExit();
        gfxExit();

        return 1;
    }

    // ========================================================
    // BUFFER
    // ========================================================

    u8 *mic_buffer =
        (u8 *)memalign(
            0x1000,
            MAX_BUF_SIZE);

    int16_t *play_buffer =
        (int16_t *)linearAlloc(
            MAX_BUF_SIZE);

    Track tracks[NUM_TRACKS];

    bool allocationError =
        (!mic_buffer ||
         !play_buffer);

    for (
        int i = 0;
        i < NUM_TRACKS;
        i++)
    {

        tracks[i].buffer =
            (int16_t *)linearAlloc(
                MAX_BUF_SIZE);

        tracks[i].active =
            false;

        tracks[i].peak =
            0;

        tracks[i].volume =
            DEFAULT_VOLUME;

        tracks[i].speedState =
            1;

        if (
            tracks[i].buffer)
        {

            memset(
                tracks[i].buffer,
                0,
                MAX_BUF_SIZE);
        }

        else
        {

            allocationError =
                true;
        }
    }

    if (
        allocationError)
    {

        if (play_buffer)
            linearFree(
                play_buffer);

        if (mic_buffer)
            free(
                mic_buffer);

        for (
            int i = 0;
            i < NUM_TRACKS;
            i++)
        {

            if (
                tracks[i].buffer)
            {

                linearFree(
                    tracks[i].buffer);
            }
        }

        C2D_SpriteSheetFree(
            uiSheet);

        C2D_TextBufDelete(
            textBuf);

        C2D_Fini();
        C3D_Fini();

        romfsExit();
        gfxExit();

        return 1;
    }

    memset(
        play_buffer,
        0,
        MAX_BUF_SIZE);

    // ========================================================
    // MICROFONO / AUDIO
    // ========================================================

    ndspInit();

    Result micInitResult =
        micInit(
            mic_buffer,
            MAX_BUF_SIZE);

    if (
        R_FAILED(
            micInitResult))
    {

        ndspExit();

        // cleanup minimale
        linearFree(
            play_buffer);

        for (
            int i = 0;
            i < NUM_TRACKS;
            i++)
        {

            linearFree(
                tracks[i].buffer);
        }

        free(
            mic_buffer);

        C2D_SpriteSheetFree(
            uiSheet);

        C2D_TextBufDelete(
            textBuf);

        C2D_Fini();
        C3D_Fini();

        romfsExit();
        gfxExit();

        return 1;
    }

    // Dimensione reale utilizzabile dal MIC.
    //
    // micGetSampleDataSize() è prevista proprio
    // per conoscere l'area dati disponibile.

    u32 micDataSize =
        micGetSampleDataSize();

    MICU_SetPower(
        true);

    MICU_SetGain(
        7);

    // NOTA:
    //
    // NON chiamiamo MICU_StartSampling() qui.
    //
    // Il microfono è inizializzato e alimentato,
    // ma NON sta ancora registrando.

    ndspChnReset(0);

    ndspChnSetRate(
        0,
        (float)SAMPLE_RATE);

    ndspChnSetFormat(
        0,
        NDSP_FORMAT_MONO_PCM16);

    memset(
        &masterWave,
        0,
        sizeof(masterWave));

    // ========================================================
    // STATO
    // ========================================================

    int selectedSeconds =
        5;

    bool timerConfirmed =
        false;

    size_t active_buf_size =
        0;

    size_t total_samples =
        0;

    u64 globalStartTime =
        0;

    int selectedTrack =
        0;

    ControlType selectedControl =
        CONTROL_REC;

    bool editingSpeed =
        false;

    bool isRecording =
        false;

    // Punto del loop in cui è partita la registrazione.
    size_t recStartSample =
        0;

    // true se al momento del REC c'era già audio in play.
    bool recWhilePlaying =
        false;

    int recordingTrack =
        -1;

    int masterVolume =
        DEFAULT_VOLUME;

    float vuLevel =
        0.0f;

    // Pannello File

    FileFocus fileFocus =
        FOCUS_TRACKS;

    int fileAction =
        FILE_SAVE;

    int fileSlot =
        0;

    bool waitingConfirm =
        false;

    const char *fileMessage =
        "";

    u64 fileMessageTime =
        0;

    // Si riempie quando si apre una cartella.
    bool slotUsed[NUM_SLOTS] = {false};

    // Home

    std::vector<std::string> folders =
        listFolders();

    int selectedFolder =
        0;

    const char *homeMessage =
        "";

    // ========================================================
    // MAIN LOOP
    // ========================================================

    while (
        aptMainLoop())
    {

        hidScanInput();

        u32 kDown =
            hidKeysDown();

        u32 kHeld =
            hidKeysHeld();

        // ====================================================
        // START
        // ====================================================

        if (
            kDown &
            KEY_START)
        {

            break;
        }

        // ====================================================
        // SCELTA DURATA
        // ====================================================

        if (
            !timerConfirmed)
        {

            int folderCount =
                folders.size();

            // SU/GIU: cartella (circolare)
            if ((kDown & KEY_DUP) && folderCount > 0)
                selectedFolder = (selectedFolder + folderCount - 1) % folderCount;

            if ((kDown & KEY_DDOWN) && folderCount > 0)
                selectedFolder = (selectedFolder + 1) % folderCount;

            // SX/DX: durata
            if ((kDown & KEY_DRIGHT) && selectedSeconds < MAX_SECONDS)
                selectedSeconds++;

            if ((kDown & KEY_DLEFT) && selectedSeconds > 1)
                selectedSeconds--;

            // Y: nuova cartella
            if (kDown & KEY_Y)
            {
                std::string name = createFolder();

                if (!name.empty())
                {
                    folders = listFolders();

                    for (size_t i = 0; i < folders.size(); i++)
                    {
                        if (folders[i] == name)
                            selectedFolder = i;
                    }

                    homeMessage = "";
                }
            }

            else if ((kDown & KEY_A) && folderCount == 0)
            {
                homeMessage = "Premi Y per creare una cartella";
            }

            else if (
                kDown &
                KEY_A)
            {

                currentFolder =
                    folders[selectedFolder];

                for (int i = 0; i < NUM_SLOTS; i++)
                    slotUsed[i] = slotExists(i);

                fileSlot = 0;
                fileMessage = "";
                homeMessage = "";

                // IMPORTANTE:
                //
                // La dimensione AUDIO è quella reale,
                // non quella allineata della memoria.

                active_buf_size =
                    selectedSeconds *
                    SAMPLE_RATE *
                    sizeof(int16_t);

                // Sicurezza rispetto all'area MIC reale.

                if (
                    active_buf_size >
                    micDataSize)
                {

                    active_buf_size =
                        micDataSize;

                    // PCM16 = multiplo di 2

                    active_buf_size &=
                        ~1;
                }

                total_samples =
                    active_buf_size /
                    sizeof(int16_t);

                globalStartTime =
                    osGetTime();

                timerConfirmed =
                    true;
            }
        }

        // ====================================================
        // MIXER
        // ====================================================

        else
        {

            // =================================================
            // SPEED EDIT
            // =================================================

            if (
                fileFocus != FOCUS_TRACKS)
            {

                const char *message = NULL;

                if (kDown & (KEY_DUP | KEY_DDOWN))
                {
                    int step = (kDown & KEY_DUP) ? -1 : 1;

                    if (fileFocus == FOCUS_ICONS)
                        fileAction = (fileAction + step + 3) % 3;
                    else
                        fileSlot = (fileSlot + step + NUM_SLOTS) % NUM_SLOTS;

                    waitingConfirm = false;
                }

                // B o sinistra: torna indietro di un passo.
                if (kDown & (KEY_B | KEY_DLEFT))
                {
                    // Uscendo verso sinistra si arriva alla traccia 4.
                    if (fileFocus == FOCUS_ICONS && (kDown & KEY_DLEFT))
                        selectedTrack = NUM_TRACKS - 1;

                    fileFocus = (fileFocus == FOCUS_SLOTS) ? FOCUS_ICONS : FOCUS_TRACKS;
                    waitingConfirm = false;
                }

                // Destra dalle icone: va direttamente ai loop, pronti da aprire.
                else if ((kDown & KEY_DRIGHT) && fileFocus == FOCUS_ICONS)
                {
                    fileAction = FILE_OPEN;
                    fileFocus = FOCUS_SLOTS;
                    waitingConfirm = false;
                }

                // Destra dai loop: si ricomincia dalla traccia 1.
                else if (kDown & KEY_DRIGHT)
                {
                    selectedTrack = 0;
                    fileFocus = FOCUS_TRACKS;
                    waitingConfirm = false;
                }

                else if (kDown & KEY_A)
                {
                    if (isRecording)
                    {
                        message = "Ferma prima il REC";
                    }

                    else if (fileFocus == FOCUS_ICONS && fileAction != FILE_NEW)
                    {
                        fileFocus = FOCUS_SLOTS;
                    }

                    // NUOVO: chiede conferma, poi torna alla scelta durata.
                    else if (fileAction == FILE_NEW)
                    {
                        if (!waitingConfirm)
                        {
                            waitingConfirm = true;
                            message = "A per cancellare tutto";
                        }
                        else
                        {
                            ndspChnWaveBufClear(0);

                            for (int t = 0; t < NUM_TRACKS; t++)
                            {
                                memset(tracks[t].buffer, 0, MAX_BUF_SIZE);
                                tracks[t].active = false;
                                tracks[t].peak = 0;
                                tracks[t].volume = DEFAULT_VOLUME;
                                tracks[t].speedState = 1;
                            }

                            masterVolume = DEFAULT_VOLUME;
                            vuLevel = 0.0f;
                            selectedTrack = 0;
                            selectedControl = CONTROL_REC;
                            fileFocus = FOCUS_TRACKS;
                            waitingConfirm = false;
                            timerConfirmed = false;
                        }
                    }

                    // SALVA: chiede conferma solo se lo slot è occupato.
                    else if (fileAction == FILE_SAVE)
                    {
                        if (slotUsed[fileSlot] && !waitingConfirm)
                        {
                            waitingConfirm = true;
                            message = "A per sovrascrivere";
                        }
                        else
                        {
                            bool ok = saveLoop(fileSlot, tracks, masterVolume, total_samples);

                            slotUsed[fileSlot] = slotExists(fileSlot);
                            message = ok ? "Salvato" : "Errore salvataggio";
                            waitingConfirm = false;
                        }
                    }

                    // APRI
                    else
                    {
                        if (!slotUsed[fileSlot])
                        {
                            message = "Slot vuoto";
                        }

                        else if (loadLoop(fileSlot, tracks, &masterVolume, &total_samples, micDataSize))
                        {
                            active_buf_size = total_samples * sizeof(int16_t);

                            selectedSeconds = clampValue(
                                (total_samples + SAMPLE_RATE / 2) / SAMPLE_RATE,
                                1,
                                MAX_SECONDS);

                            update_master_mix(
                                tracks,
                                masterVolume,
                                play_buffer,
                                total_samples,
                                active_buf_size);

                            update_ndsp(
                                play_buffer,
                                total_samples);

                            globalStartTime = osGetTime();
                            vuLevel = 0.0f;
                            message = "Caricato";
                        }

                        else
                        {
                            message = "File non valido";
                        }
                    }
                }

                if (message)
                {
                    fileMessage = message;
                    fileMessageTime = osGetTime();
                }
            }

            else if (
                editingSpeed)
            {

                if (
                    kDown &
                    KEY_DLEFT)
                {

                    if (
                        tracks[selectedTrack].speedState >
                        0)
                    {

                        tracks[selectedTrack].speedState--;
                    }
                }

                if (
                    kDown &
                    KEY_DRIGHT)
                {

                    if (
                        tracks[selectedTrack].speedState <
                        2)
                    {

                        tracks[selectedTrack].speedState++;
                    }
                }

                if (
                    kDown &
                    KEY_A)
                {

                    editingSpeed =
                        false;
                }

                if (
                    kDown &
                    KEY_B)
                {

                    editingSpeed =
                        false;
                }
            }

            // =================================================
            // NAVIGAZIONE NORMALE
            // =================================================

            else
            {

                // TRACK (a sinistra della 1 c'è il pannello File)

                if (
                    kDown &
                    KEY_DLEFT)
                {

                    if (
                        selectedTrack >
                        0)
                    {

                        selectedTrack--;
                    }

                    else
                    {

                        fileFocus =
                            FOCUS_ICONS;
                    }
                }

                if (
                    kDown &
                    KEY_DRIGHT)
                {

                    if (
                        selectedTrack <
                        NUM_TRACKS - 1)
                    {

                        selectedTrack++;
                    }

                    else
                    {

                        fileFocus =
                            FOCUS_ICONS;
                    }
                }

                // CONTROLLO (circolare: 4 voci)

                if (
                    kDown &
                    KEY_DUP)
                {

                    selectedControl =
                        (ControlType)((selectedControl + 3) % 4);
                }

                if (
                    kDown &
                    KEY_DDOWN)
                {

                    selectedControl =
                        (ControlType)((selectedControl + 1) % 4);
                }

                // =================================================
                // A
                // =================================================

                if (
                    (kDown &
                     KEY_A) &&
                    fileFocus == FOCUS_TRACKS)
                {

                    // =============================================
                    // REC
                    // =============================================

                    if (
                        selectedControl ==
                        CONTROL_REC)
                    {

                        // =========================================
                        // START REC
                        // =========================================

                        if (
                            !isRecording)
                        {

                            // -------------------------------------
                            // PULISCE IL BUFFER MICROFONO
                            //
                            // Così non può esistere audio
                            // precedente alla pressione REC.
                            // -------------------------------------

                            memset(
                                mic_buffer,
                                0,
                                MAX_BUF_SIZE);

                            // -------------------------------------
                            // START SAMPLING
                            //
                            // IL MICROFONO COMINCIA DAVVERO QUI.
                            // -------------------------------------

                            Result startResult =
                                MICU_StartSampling(
                                    MICU_ENCODING_PCM16_SIGNED,
                                    MICU_SAMPLE_RATE_16360,
                                    0,
                                    active_buf_size,
                                    true);

                            // Procediamo SOLO se il MIC
                            // ha iniziato correttamente.

                            if (
                                R_SUCCEEDED(
                                    startResult))
                            {

                                recWhilePlaying =
                                    false;

                                for (
                                    int t = 0;
                                    t < NUM_TRACKS;
                                    t++)
                                {

                                    if (tracks[t].active)
                                        recWhilePlaying = true;
                                }

                                // Se c'è già audio ci si aggancia al
                                // punto attuale del loop, altrimenti da 0.

                                recStartSample =
                                    recWhilePlaying
                                        ? ndspChnGetSamplePos(0) % total_samples
                                        : 0;

                                recordingTrack =
                                    selectedTrack;

                                isRecording =
                                    true;
                            }
                        }

                        // =========================================
                        // STOP REC
                        // =========================================

                        else if (
                            recordingTrack ==
                            selectedTrack)
                        {

                            // -------------------------------------
                            // IL MICROFONO SMETTE DI REGISTRARE QUI
                            // -------------------------------------

                            MICU_StopSampling();

                            isRecording =
                                false;

                            // Ora il CPU deve rileggere i dati
                            // scritti dal servizio MIC.

                            DSP_InvalidateDataCache(
                                mic_buffer,
                                active_buf_size);

                            int16_t *mic_ptr =
                                (int16_t *)
                                    mic_buffer;

                            // =====================================
                            // COPIA AUDIO
                            // =====================================

                            for (
                                size_t i = 0;
                                i < total_samples;
                                i++)
                            {

                                size_t pos =
                                    (recStartSample + i) %
                                    total_samples;

                                int32_t sample =
                                    (int32_t)tracks[recordingTrack].buffer[pos] +
                                    mic_ptr[i];

                                if (sample > 32767)
                                    sample = 32767;

                                if (sample < -32768)
                                    sample = -32768;

                                tracks[recordingTrack].buffer[pos] =
                                    (int16_t)sample;
                            }

                            // =====================================
                            // ATTIVA TRACCIA
                            // =====================================

                            tracks[recordingTrack].active =
                                true;

                            tracks[recordingTrack].peak =
                                calculate_peak(
                                    tracks[recordingTrack].buffer,

                                    total_samples);

                            // =====================================
                            // MIX
                            // =====================================

                            update_master_mix(
                                tracks,
                                masterVolume,
                                play_buffer,
                                total_samples,
                                active_buf_size);

                            // =====================================
                            // PLAYBACK
                            // =====================================

                            if (
                                !recWhilePlaying)
                            {

                                update_ndsp(
                                    play_buffer,
                                    total_samples);

                                // Riallinea la timeline al playback.

                                globalStartTime =
                                    osGetTime();
                            }

                            recordingTrack =
                                -1;
                        }
                    }

                    // =============================================
                    // SPEED
                    // =============================================

                    else if (
                        selectedControl ==
                        CONTROL_SPEED)
                    {

                        editingSpeed =
                            true;
                    }

                    // =============================================
                    // REV
                    // =============================================

                    else if (
                        selectedControl ==
                        CONTROL_REV)
                    {

                        // futuro
                    }

                    // =============================================
                    // ERS
                    // =============================================

                    else if (
                        selectedControl ==
                        CONTROL_ERS)
                    {

                        if (
                            !isRecording)
                        {

                            tracks[selectedTrack].active =
                                false;

                            tracks[selectedTrack].peak =
                                0;

                            memset(
                                tracks[selectedTrack].buffer,
                                0,
                                active_buf_size);

                            update_master_mix(
                                tracks,
                                masterVolume,
                                play_buffer,
                                total_samples,
                                active_buf_size);
                        }
                    }
                }
            }

            // =================================================
            // TOUCH FADER
            // =================================================

            if (
                kHeld &
                KEY_TOUCH)
            {

                touchPosition touch;

                hidTouchRead(
                    &touch);

                int fader =
                    findTouchedFader(
                        touch.px,
                        touch.py);

                if (
                    fader >= 0)
                {

                    int newVolume =
                        yToVolume(
                            touch.py);

                    // TRACK

                    if (
                        fader <
                        NUM_TRACKS)
                    {

                        if (
                            tracks[fader].volume !=
                            newVolume)
                        {

                            tracks[fader].volume =
                                newVolume;

                            if (
                                !isRecording)
                            {

                                update_master_mix(
                                    tracks,
                                    masterVolume,
                                    play_buffer,
                                    total_samples,
                                    active_buf_size);
                            }
                        }
                    }

                    // MASTER

                    else
                    {

                        if (
                            masterVolume !=
                            newVolume)
                        {

                            masterVolume =
                                newVolume;

                            if (
                                !isRecording)
                            {

                                update_master_mix(
                                    tracks,
                                    masterVolume,
                                    play_buffer,
                                    total_samples,
                                    active_buf_size);
                            }
                        }
                    }
                }
            }
        }

        // ====================================================
        // VU
        // ====================================================

        if (
            timerConfirmed)
        {

            u64 elapsed =
                osGetTime() -
                globalStartTime;

            u64 loopMs =
                (u64)
                    selectedSeconds *
                1000;

            u32 positionMs =
                (u32)(elapsed %
                      loopMs);

            size_t samplePosition =
                ((size_t)
                     positionMs *
                 SAMPLE_RATE) /
                1000;

            float targetVU =
                calculateVU(
                    tracks,
                    masterVolume,
                    samplePosition,
                    total_samples);

            // Attack

            if (
                targetVU >
                vuLevel)
            {

                vuLevel =
                    targetVU;
            }

            // Release

            else
            {

                vuLevel *=
                    0.88f;

                if (
                    vuLevel <
                    0.001f)
                {

                    vuLevel =
                        0.0f;
                }
            }
        }

        // ====================================================
        // RENDER
        // ====================================================

        C2D_TextBufClear(
            textBuf);

        C3D_FrameBegin(
            C3D_FRAME_SYNCDRAW);

        // ====================================================
        // TOP
        // ====================================================

        C2D_TargetClear(
            top,
            C2D_Color32(
                0,
                0,
                0,
                255));

        C2D_SceneBegin(
            top);

        if (
            timerConfirmed)
        {

            drawTop(
                tracks,

                selectedTrack,
                selectedControl,

                isRecording,
                recordingTrack,

                vuLevel,
                fileFocus == FOCUS_TRACKS);

            drawFilePanel(
                fileFocus,
                fileAction,
                fileSlot,
                waitingConfirm,
                slotUsed);

            // Cartella della sessione.
            drawText(
                textBuf,
                currentFolder.c_str(),
                262,
                224,
                0.4f,
                C2D_Color32(200, 200, 200, 255));

            // Messaggio per 2 secondi.
            if (
                osGetTime() - fileMessageTime <
                2000)
            {

                drawText(
                    textBuf,
                    fileMessage,
                    262,
                    208,
                    0.45f,
                    C2D_Color32(255, 255, 255, 255));
            }
        }

        else
        {

            drawText(
                textBuf,
                "LOOPING STATION V98",
                88,
                60,
                0.75f,

                C2D_Color32(
                    255,
                    255,
                    255,
                    255));

            char buffer[32];

            snprintf(
                buffer,
                sizeof(buffer),
                "Loop: %d secondi",
                selectedSeconds);

            drawText(
                textBuf,
                buffer,
                125,
                120,
                0.60f,

                C2D_Color32(
                    255,
                    255,
                    255,
                    255));

            drawText(
                textBuf,
                "SU/GIU cartella   SX/DX durata",
                80,
                170,
                0.45f,

                C2D_Color32(
                    200,
                    200,
                    200,
                    255));

            drawText(
                textBuf,
                "A apri cartella   Y nuova",
                105,
                195,
                0.45f,
                C2D_Color32(200, 200, 200, 255));
        }

        // ====================================================
        // BOTTOM
        // ====================================================

        C2D_TargetClear(
            bottom,
            C2D_Color32(
                0,
                0,
                0,
                255));

        C2D_SceneBegin(
            bottom);

        if (
            timerConfirmed)
        {

            drawBottom(
                tracks,
                masterVolume,

                isRecording,
                recordingTrack);
        }

        else
        {

            // Schermo inferiore della home.
            drawImage(
                IMG_HOME_BG,
                0,
                0,
                0.0f);

            drawText(
                textBuf,
                folders.empty() ? "Nessuna cartella: premi Y" : "Cartelle",
                20,
                8,
                0.55f,
                C2D_Color32(255, 255, 255, 255));

            // La lista scorre per tenere visibile la selezione.
            int first =
                selectedFolder < VISIBLE_FOLDERS
                    ? 0
                    : selectedFolder - VISIBLE_FOLDERS + 1;

            for (
                int row = 0;
                row < VISIBLE_FOLDERS &&
                first + row < (int)folders.size();
                row++)
            {

                float y =
                    32.0f + row * 21.0f;

                if (first + row == selectedFolder)
                {
                    C2D_DrawRectSolid(
                        14.0f, y - 1.0f, 0.4f,
                        292.0f, 19.0f,
                        C2D_Color32(255, 220, 120, 90));
                }

                drawText(
                    textBuf,
                    folders[first + row].c_str(),
                    20,
                    y,
                    0.5f,
                    C2D_Color32(230, 230, 230, 255));
            }

            drawText(
                textBuf,
                homeMessage,
                20,
                200,
                0.45f,
                C2D_Color32(255, 220, 120, 255));
        }

        C3D_FrameEnd(0);
    }

    // ========================================================
    // CLEANUP
    // ========================================================

    // Se usciamo mentre REC è ancora attivo,
    // fermiamo prima il campionamento.

    if (
        isRecording)
    {

        MICU_StopSampling();
    }

    MICU_SetPower(
        false);

    micExit();

    ndspExit();

    if (
        uiSheet)
    {

        C2D_SpriteSheetFree(
            uiSheet);
    }

    C2D_TextBufDelete(
        textBuf);

    if (
        play_buffer)
    {

        linearFree(
            play_buffer);
    }

    for (
        int i = 0;
        i < NUM_TRACKS;
        i++)
    {

        if (
            tracks[i].buffer)
        {

            linearFree(
                tracks[i].buffer);
        }
    }

    if (
        mic_buffer)
    {

        free(
            mic_buffer);
    }

    C2D_Fini();

    C3D_Fini();

    romfsExit();

    gfxExit();

    return 0;
}