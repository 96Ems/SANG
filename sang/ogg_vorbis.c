// SANG — décodage OGG Vorbis (libvorbisfile système) en flux stéréo 48 kHz.
// Ouverture depuis un tampon mémoire (copié dans le handle : le tampon source
// peut être libéré après l'appel), décodage incrémental par blocs sur le fil
// appelant, bouclage automatique en fin de flux. Les assets sont préparés avec
// un fondu de boucle cuit (voir audio_loop_wrap) : le raccord de boucle est
// continu par construction, aucun trou audible. Ce décodeur est appelé par le
// fil principal (pompe musique), jamais par le fil de mixage temps réel.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vorbis/vorbisfile.h>

#define SANG_OGG_RATE 48000u
#define SANG_OGG_ERR_FORMAT 1u
#define SANG_OGG_ERR_RATE 2u
#define SANG_OGG_ERR_CHANNELS 3u
#define SANG_OGG_ERR_EMPTY 4u
#define SANG_OGG_ERR_DECODE 5u
#define SANG_OGG_ERR_MEMORY 6u

typedef struct {
    OggVorbis_File vf;
    uint8_t *data;      // copie des octets source
    uint64_t len;
    uint64_t pos;       // curseur des callbacks mémoire
    uint64_t total_frames;
    uint64_t loops;     // bouclages effectués
    uint64_t error;     // dernière erreur de décodage (0 = aucune)
    uint64_t rate;
    int channels;
    int live;
} SangOgg;

static size_t sang_ogg_read_cb(void *ptr, size_t size, size_t nmemb, void *datasource) {
    SangOgg *s = (SangOgg *)datasource;
    if (size == 0u) return 0u;
    uint64_t avail = (s->pos < s->len) ? (s->len - s->pos) : 0u;
    uint64_t want = (uint64_t)size * (uint64_t)nmemb;
    uint64_t n = (want < avail) ? want : avail;
    if (n > 0u) {
        memcpy(ptr, s->data + s->pos, (size_t)n);
        s->pos += n;
    }
    return (size_t)(n / (uint64_t)size);
}

static int sang_ogg_seek_cb(void *datasource, ogg_int64_t offset, int whence) {
    SangOgg *s = (SangOgg *)datasource;
    ogg_int64_t base = 0;
    if (whence == SEEK_CUR) base = (ogg_int64_t)s->pos;
    else if (whence == SEEK_END) base = (ogg_int64_t)s->len;
    else if (whence != SEEK_SET) return -1;
    ogg_int64_t np = base + offset;
    if (np < 0 || (uint64_t)np > s->len) return -1;
    s->pos = (uint64_t)np;
    return 0;
}

static long sang_ogg_tell_cb(void *datasource) {
    return (long)((SangOgg *)datasource)->pos;
}

static int sang_ogg_close_cb(void *datasource) {
    (void)datasource;
    return 0; // la copie est libérée par sang_ogg_close
}

// err[0] = code d'erreur, err[1] = fréquence lue, err[2] = canaux lus.
uint64_t sang_ogg_open(const uint8_t *data, uint64_t len, uint64_t *err, uint64_t err_cap) {
    if (err && err_cap > 0u) { err[0] = 0u; err[1] = 0u; err[2] = 0u; }
    if (!data || len == 0u) {
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_EMPTY;
        return 0u;
    }
    SangOgg *s = (SangOgg *)calloc(1u, sizeof(SangOgg));
    if (!s) {
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_MEMORY;
        return 0u;
    }
    s->data = (uint8_t *)malloc((size_t)len);
    if (!s->data) {
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_MEMORY;
        return 0u;
    }
    memcpy(s->data, data, (size_t)len);
    s->len = len;
    s->pos = 0u;
    ov_callbacks cb;
    cb.read_func = sang_ogg_read_cb;
    cb.seek_func = sang_ogg_seek_cb;
    cb.close_func = sang_ogg_close_cb;
    cb.tell_func = sang_ogg_tell_cb;
    if (ov_open_callbacks((void *)s, &s->vf, NULL, 0, cb) < 0) {
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_FORMAT;
        return 0u;
    }
    vorbis_info *vi = ov_info(&s->vf, -1);
    if (!vi) {
        ov_clear(&s->vf);
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_FORMAT;
        return 0u;
    }
    s->rate = (uint64_t)vi->rate;
    s->channels = vi->channels;
    if (err && err_cap > 1u) err[1] = s->rate;
    if (err && err_cap > 2u) err[2] = (uint64_t)vi->channels;
    if (vi->rate != (long)SANG_OGG_RATE) {
        ov_clear(&s->vf);
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_RATE;
        return 0u;
    }
    if (vi->channels < 1 || vi->channels > 2) {
        ov_clear(&s->vf);
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_CHANNELS;
        return 0u;
    }
    double total = ov_time_total(&s->vf, -1);
    if (total <= 0.0) {
        ov_clear(&s->vf);
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_EMPTY;
        return 0u;
    }
    s->total_frames = (uint64_t)(total * (double)SANG_OGG_RATE + 0.5);
    if (s->total_frames == 0u) {
        ov_clear(&s->vf);
        free(s->data);
        free(s);
        if (err && err_cap > 0u) err[0] = SANG_OGG_ERR_EMPTY;
        return 0u;
    }
    s->live = 1;
    return (uint64_t)(uintptr_t)s;
}

// Décode jusqu'à max_frames trames dans out (stéréo entrelacé, out_count
// flottants disponibles). Boucle au début du flux en fin de fichier.
uint64_t sang_ogg_decode(uint64_t handle, float *out, uint64_t out_count, uint64_t max_frames) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    if (!s || !s->live || !out) return 0u;
    uint64_t cap_frames = out_count / 2u;
    uint64_t want = (max_frames < cap_frames) ? max_frames : cap_frames;
    uint64_t written = 0u;
    int zero_wraps = 0;
    while (written < want) {
        float **pcm = NULL;
        int link = 0;
        long rc = ov_read_float(&s->vf, &pcm, (int)(want - written), &link);
        if (rc > 0) {
            long n = rc;
            for (long i = 0; i < n; i++) {
                float l = pcm[0][i];
                float r = (s->channels == 2) ? pcm[1][i] : l;
                out[(written + (uint64_t)i) * 2u] = l;
                out[(written + (uint64_t)i) * 2u + 1u] = r;
            }
            written += (uint64_t)n;
            zero_wraps = 0;
        } else if (rc == 0) {
            // Fin de flux : retour au début (fondu de boucle cuit dans l'asset).
            if (ov_pcm_seek(&s->vf, 0) != 0) { s->error = SANG_OGG_ERR_DECODE; break; }
            s->loops += 1u;
            zero_wraps += 1;
            if (zero_wraps > 2) { s->error = SANG_OGG_ERR_DECODE; break; }
        } else if (rc == OV_HOLE) {
            zero_wraps += 1;
            if (zero_wraps > 8) { s->error = SANG_OGG_ERR_DECODE; break; }
        } else {
            s->error = SANG_OGG_ERR_DECODE;
            break;
        }
    }
    return written;
}

uint64_t sang_ogg_total_frames(uint64_t handle) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    return (s && s->live) ? s->total_frames : 0u;
}

uint64_t sang_ogg_channels(uint64_t handle) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    return (s && s->live) ? (uint64_t)s->channels : 0u;
}

uint64_t sang_ogg_loops(uint64_t handle) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    return (s && s->live) ? s->loops : 0u;
}

uint64_t sang_ogg_error(uint64_t handle) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    return (s && s->live) ? s->error : SANG_OGG_ERR_DECODE;
}

uint64_t sang_ogg_close(uint64_t handle) {
    SangOgg *s = (SangOgg *)(uintptr_t)handle;
    if (s && s->live) {
        ov_clear(&s->vf);
        free(s->data);
        s->live = 0;
        free(s);
    }
    return 1u;
}