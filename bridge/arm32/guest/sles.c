/* libOpenSLES.so without sound (arm32 trial): its interface ids, and an engine that says it is not supported, so an app starts silent */
typedef const struct { unsigned d[4]; } *Id;
#define ID(n, k) static const struct { unsigned d[4]; } v_##n = {{k, 0x41504b4c, 0x41595245, 0x52333200}}; const Id SL_IID_##n = (Id)&v_##n;
ID(NULL, 0) ID(OBJECT, 1) ID(AUDIOIODEVICECAPABILITIES, 2) ID(LED, 3) ID(VIBRA, 4) ID(METADATAEXTRACTION, 5) ID(METADATATRAVERSAL, 6) ID(DYNAMICSOURCE, 7) ID(OUTPUTMIX, 8)
ID(PLAY, 9) ID(PREFETCHSTATUS, 10) ID(PLAYBACKRATE, 11) ID(SEEK, 12) ID(RECORD, 13) ID(EQUALIZER, 14) ID(VOLUME, 15) ID(DEVICEVOLUME, 16) ID(BUFFERQUEUE, 17)
ID(PRESETREVERB, 18) ID(ENVIRONMENTALREVERB, 19) ID(EFFECTSEND, 20) ID(3DGROUPING, 21) ID(3DCOMMIT, 22) ID(3DLOCATION, 23) ID(3DDOPPLER, 24) ID(3DSOURCE, 25)
ID(3DMACROSCOPIC, 26) ID(MUTESOLO, 27) ID(DYNAMICINTERFACEMANAGEMENT, 28) ID(MIDIMESSAGE, 29) ID(MIDITIME, 30) ID(MIDITEMPO, 31) ID(MIDIMUTESOLO, 32) ID(THREADSYNC, 33)
ID(AUDIODECODERCAPABILITIES, 34) ID(AUDIOENCODERCAPABILITIES, 35) ID(AUDIOENCODER, 36) ID(BASSBOOST, 37) ID(PITCH, 38) ID(RATEPITCH, 39) ID(VIRTUALIZER, 40)
ID(VISUALIZATION, 41) ID(ENGINE, 42) ID(ENGINECAPABILITIES, 43) ID(ANDROIDEFFECT, 44) ID(ANDROIDEFFECTCAPABILITIES, 45) ID(ANDROIDEFFECTSEND, 46)
ID(ANDROIDCONFIGURATION, 47) ID(ANDROIDSIMPLEBUFFERQUEUE, 48) ID(ANDROIDBUFFERQUEUESOURCE, 49)
unsigned slCreateEngine(void *engine, unsigned n, const void *o, unsigned k, const void *i, const void *r) { (void)n; (void)o; (void)k; (void)i; (void)r; if (engine) *(void **)engine = 0; return 12; /* SL_RESULT_FEATURE_UNSUPPORTED */ }
unsigned slQueryNumSupportedEngineInterfaces(unsigned *n) { if (n) *n = 0; return 0; }
unsigned slQuerySupportedEngineInterfaces(unsigned i, void *id) { (void)i; (void)id; return 2; /* SL_RESULT_PARAMETER_INVALID */ }
