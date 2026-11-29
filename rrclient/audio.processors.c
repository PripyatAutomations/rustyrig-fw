// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/audio.processors.h>
#include <math.h>
#include <string.h>

static float bounded(float v,float low,float high) {
   return isfinite(v)?fminf(high,fmaxf(low,v)):low;
}
static float coefficient(float ms,unsigned rate) {
   if(ms<=0.f || !rate) { return 1.f; }
   return -expm1f(-1000.f/(ms*(float)rate));
}
static float dbfs(float rms) {
   return 20.f*log10f(fmaxf(rms,1e-9f));
}
void rr_audio_gate_init(rr_audio_gate_t *g,unsigned rate,unsigned channels) {
   if(!g) { return; }
   memset(g,0,sizeof(*g));
   g->sample_rate=rate;
   g->channels=channels;
   rr_audio_gate_set(g,-36.f,-42.f,5.f,100.f,150.f);
}
void rr_audio_gate_set(rr_audio_gate_t *g,float open_db,float close_db,
                       float attack_ms,float release_ms,float hang_ms) {
   if(!g) { return; }
   g->threshold_open_db=bounded(open_db,-120.f,20.f);
   g->threshold_close_db=bounded(close_db,-120.f,g->threshold_open_db);
   g->attack_ms=bounded(attack_ms,0.f,5000.f);
   g->release_ms=bounded(release_ms,0.f,5000.f);
   g->hang_ms=bounded(hang_ms,0.f,10000.f);
}
void rr_audio_squelch_set(rr_audio_gate_t *g,float open_level,float close_level) {
   if(!g) { return; }
   /* External control is represented as normalized linear level but uses
    * the same gate envelope and thresholds as the RMS noise gate. */
   float on=bounded(open_level,0.00001f,1.f);
   float off=bounded(close_level,0.00001f,on);
   g->threshold_open_db=dbfs(on);
   g->threshold_close_db=dbfs(off);
}
float rr_audio_gate_process(rr_audio_gate_t *g,const float *in,float *out,
                            size_t frames,float control) {
   if(!g || !in || !out || !g->sample_rate ||
      (g->channels!=1 && g->channels!=2)) { return 0.f; }
   float attack=coefficient(g->attack_ms,g->sample_rate);
   float release=coefficient(g->release_ms,g->sample_rate);
   float meter=coefficient(10.f,g->sample_rate);
   unsigned maxhang=(unsigned)(g->hang_ms*.001f*g->sample_rate);
   for(size_t f=0;f<frames;f++) {
      float peak=0.f;
      for(unsigned ch=0;ch<g->channels;ch++) {
         float v=in[f*g->channels+ch];
         peak=fmaxf(peak,fabsf(isfinite(v)?v:0.f));
      }
      float signal=control>=0.f?bounded(control,0.f,1.f):peak;
      g->energy+=(signal-g->energy)*meter;
      float measured=dbfs(g->energy);
      if(measured>=g->threshold_open_db) {
         g->open=true;
         g->hang_frames=maxhang;
      } else if(g->open && measured>=g->threshold_close_db) {
         g->hang_frames=maxhang;
      } else if(g->hang_frames) {
         g->hang_frames--;
      } else {
         g->open=false;
      }
      float target=g->open?1.f:0.f;
      g->gain+=(target-g->gain)*(g->open?attack:release);
      for(unsigned ch=0;ch<g->channels;ch++) {
         float v=in[f*g->channels+ch];
         out[f*g->channels+ch]=(isfinite(v)?v:0.f)*g->gain;
      }
   }
   return g->gain;
}
void rr_audio_switch_init(rr_audio_switch_t *sw,unsigned rate,unsigned channels) {
   if(!sw) { return; }
   memset(sw,0,sizeof(*sw));
   sw->sample_rate=rate;
   sw->channels=channels;
   rr_audio_switch_set(sw,.6f,.4f,5.f);
}
void rr_audio_switch_set(rr_audio_switch_t *sw,float on,float off,float fade_ms) {
   if(!sw) { return; }
   sw->on_threshold=bounded(on,0.f,1.f);
   sw->off_threshold=bounded(off,0.f,sw->on_threshold);
   sw->crossfade_ms=bounded(fade_ms,0.f,1000.f);
}
void rr_audio_switch_process(rr_audio_switch_t *sw,const float *a,
                             const float *b,float *out,size_t frames,float select) {
   if(!sw || !a || !b || !out || !sw->sample_rate ||
      (sw->channels!=1 && sw->channels!=2)) { return; }
   select=bounded(select,0.f,1.f);
   if(select>=sw->on_threshold) { sw->select_b=true; }
   else if(select<=sw->off_threshold) { sw->select_b=false; }
   float change=sw->crossfade_ms>0.f?
      fminf(1.f,1000.f/(sw->crossfade_ms*sw->sample_rate)):1.f;
   for(size_t f=0;f<frames;f++) {
      float target=sw->select_b?1.f:0.f;
      sw->blend+=bounded(target-sw->blend,-change,change);
      for(unsigned ch=0;ch<sw->channels;ch++) {
         size_t k=f*sw->channels+ch;
         float av=isfinite(a[k])?a[k]:0.f;
         float bv=isfinite(b[k])?b[k]:0.f;
         out[k]=av*(1.f-sw->blend)+bv*sw->blend;
      }
   }
}
void rr_speech_detector_init(rr_speech_detector_t *vad,unsigned rate) {
   if(!vad) { return; }
   memset(vad,0,sizeof(*vad));
   vad->sample_rate=rate;
   vad->hang_ms=120.f;
}
float rr_speech_detector_process(rr_speech_detector_t *vad,
                                 const float *mono,size_t frames) {
   if(!vad || !mono || !vad->sample_rate || !frames) { return 0.f; }
   double power=0.;
   size_t crossings=0;
   float last=0.f;
   for(size_t i=0;i<frames;i++) {
      float v=bounded(mono[i],-1.f,1.f);
      power+=(double)v*v;
      if(i && ((v>0.f)!=(last>0.f))) { crossings++; }
      last=v;
   }
   float rms=sqrtf((float)(power/frames));
   /* Energy and zero-crossing rates reject silence and some tones/noise.
    * This is deliberately only a signal heuristic, not actual speech VAD. */
   float energy=bounded((dbfs(rms)+55.f)/45.f,0.f,1.f);
   float zcr=(float)crossings/(float)frames;
   float speech_band=bounded((zcr-.01f)/.07f,0.f,1.f)*
                     bounded((.30f-zcr)/.15f,0.f,1.f);
   float estimate=energy*(.25f+.75f*speech_band);
   float weight=bounded((float)frames/(vad->sample_rate*.08f),0.f,1.f);
   if(estimate>vad->score) {
      vad->score+=weight*(estimate-vad->score);
      vad->hang_frames=(unsigned)(vad->hang_ms*.001f*vad->sample_rate);
   } else if(vad->hang_frames>frames) {
      vad->hang_frames-=(unsigned)frames;
   } else {
      vad->hang_frames=0;
      vad->score+=weight*.5f*(estimate-vad->score);
   }
   vad->score=bounded(vad->score,0.f,1.f);
   return vad->score;
}
rr_speech_level_t rr_speech_level(float score) {
   score=bounded(score,0.f,1.f);
   if(score<.2f) { return RR_SPEECH_NONE; }
   if(score<.5f) { return RR_SPEECH_MAYBE; }
   if(score<.8f) { return RR_SPEECH_PROBABLY; }
   return RR_SPEECH_DEFINITELY;
}
