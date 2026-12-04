# Test silnika C++

`harness.cpp` renderuje zapisany stan strony (`styl1.json`, `styl2.json`, `styl3.json`, czyli wynik `nativeState()` po wybraniu stylu) przez silnik z `app/src/main/cpp` do pliku WAV i podaje, jaką część czasu rzeczywistego zajęło liczenie.

    g++ -O2 -std=c++17 -I app/src/main/cpp tools/enginetest/harness.cpp app/src/main/cpp/engine.cpp -o /tmp/hexh
    /tmp/hexh tools/enginetest/styl1.json 8 /tmp/styl1.wav 48000
