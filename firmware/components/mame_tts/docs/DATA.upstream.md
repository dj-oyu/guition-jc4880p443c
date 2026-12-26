# 学習データの出所

学習に使った文章、音素列、学習途中の重みは、このリポジトリに含みません。

## mame-yomi（読みとアクセント）

次の文章に [Haqumei](https://github.com/o24s/haqumei) 0.12.4 で読みとアクセントを付け、それを正解として学習しました。学習に使った文は、青空文庫が1,614,720文、ほかの出所が合わせて341,651文です。これとは別に2,866文を、設定を選ぶための確認に使いました。

| 出所 | 文数 | 条件 |
|---|---:|---|
| 青空文庫（下の基準で選んだ11,712作品） | 1,614,720 | 公式一覧で著作権が「なし」の作品 |
| [MDN 日本語版](https://github.com/mdn/translated-content) | 約16.3万 | CC BY-SA 2.5 |
| [JGLUE](https://github.com/yahoojapan/JGLUE)（JSQuAD、JSTS、JNLI、JCommonsenseQA） | 約18.1万 | CC BY-SA 4.0 |
| [WikipediaAnnotatedCorpus](https://github.com/ku-nlp/WikipediaAnnotatedCorpus) | 約1.0万 | CC BY-SA 4.0 |
| [UD_Japanese-GSD](https://github.com/UniversalDependencies/UD_Japanese-GSD) | 約0.8万 | CC BY-SA 4.0 |

青空文庫以外の文数は、整理前のデータで一致した数の概数です。同じ文が複数の出所にあるため、合計とは一致しません。条件は 2026-12-25 に配布元で確認しました。

### 学習から外した文章

最初の版で使っていた文章のうち、次のものを外して学習し直しました。どの文がどの出所のものかは、1文ずつ照合して決めています。

- **KWDLC と AnnotatedFKCCorpus**：この2つだけにある16,424文。前者は利用条件の明記がなく、後者は用途が学術研究に限られるためです。残した出所にも同じ文がある場合は、残しています。
- **出所を特定できない文**：1,337文。
- **青空文庫の一部の作品**：[青空文庫の公式一覧で著作権が「なし」の作品](https://huggingface.co/datasets/globis-university/aozorabunko-clean)（2023年10月版）にないか、本文の末尾に権利についての表示がある266作品。残した作品にも同じ文がある場合は、残しています。

### 単語

文章とは別に、単語592,216件も学習に使いました。語は Open JTalk の naist-jdic と UniDic（どちらも BSD-3-Clause）、[wordfreq](https://github.com/rspeer/wordfreq)（コードは Apache-2.0、データは CC BY-SA 4.0）のどれかにあるもので、「その」や助詞を付けた形を含みます。例外表は、青空文庫の文（先頭の1,000万字）と、naist-jdic か UniDic にある語だけから作っています。青空文庫以外の文と、wordfreq にしかない1,806語は、例外表には使っていません。どちらも、モデルの重みの学習と、読み候補の頻度には使っています。読み候補の一部は、IPA辞書（ipadic、条文は [LICENSES/ipadic.txt](../LICENSES/ipadic.txt)）と Haqumei で補いました。

これとは別に、日付、時刻、電話番号などの読みと、「新入社員」「飲み会」「歩道橋」の3語の読みは、規則として `src/mame-yomi.js` に書いています。

## chibi-tts-looped-cnn（声）

録音は使っていません。chibi-tts-small 0.1.0 に、Kokoro-82M（Apache-2.0）の英語音声14,000文（約11.7時間、声は af_heart と am_michael）を覚えさせ、その出力をまねさせました。英語の文の発音には [CMUdict](https://github.com/cmusphinx/cmudict)（BSD 系）を使っています。

| 文章のもと | 文数 | 条件 |
|---|---|---|
| 日本語: chibi-tts 付属の台本 | 17,011 | CC0 1.0 |
| 英語: [Common Voice](https://commonvoice.mozilla.org/) の文 | 53,060 | CC0 1.0 |

## english（英語の発音）

英語の発音は CMUdict の約12.5万語から学習しました。片仮名の読みは、[chibi-yomi](https://huggingface.co/simulacra-inc/chibi-yomi) の `words.tsv`（Apache-2.0）にある8,829語から学習しています。chibi-yomi の説明によると、この読みは LLM の合成データと Haqumei から作られ、一部は点検して直したものです。Haqumei は、知らない英単語の読みに [Kanalizer](https://github.com/VOICEVOX/kanalizer)（MIT）を使います。

モデルが間違える単語は、正しい読みとの違いを例外表に入れています。対象は、CMUdict ではよく使う8,000語、片仮名では8,829語すべてです。

これとは別に、よく使う単語のうち片仮名の読みが不自然だった232語は、読みを手で決めて `src/english.js` に書いています。

よく使う単語は、Common Voice の文（CC0 1.0）61,513文に出てくる単語を数えた頻度表（27,764語）で選びました。学習のときの単語の重みづけと、正解率を測る単語選びにも使っています。頻度の数字は `english.bin` に入っていません。頻度表は [freq_cc0.txt](../training/chibi-tts-looped-cnn/freq_cc0.txt) にあり、`count_freq.py` で作りました。
