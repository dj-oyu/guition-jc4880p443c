# Training data

This project trains nothing and contains no training data. It uses the three model files of [mame-tts](https://github.com/shunmoridev/mame-tts) unchanged. Where their training data came from is documented by mame-tts, and copied here without changes: [DATA.upstream.md](DATA.upstream.md) (Japanese; its relative links refer to the mame-tts repository).

In short:

| Model | Learned from |
|---|---|
| mame-yomi (readings, accents) | Texts from Aozora Bunko, MDN Japanese (CC BY-SA 2.5), JGLUE, WikipediaAnnotatedCorpus and UD_Japanese-GSD (CC BY-SA 4.0), labelled with Haqumei; words from naist-jdic, UniDic and wordfreq |
| chibi-tts-looped-cnn (voices) | No recordings. Output of chibi-tts-small 0.1.0, after it had learned English from synthetic speech of Kokoro-82M; texts under CC0 |
| english (pronunciation) | CMUdict, and words.tsv of chibi-yomi |

chibi-tts itself learned from synthetic speech of [Irodori-TTS v4.1-Small](https://huggingface.co/Aratako/Irodori-TTS-v4.1-Small) (MIT). According to mame-tts, its model card does not say in detail which recordings it was trained on. If you plan commercial use, take this into account and decide for yourself.
