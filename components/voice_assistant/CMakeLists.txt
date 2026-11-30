idf_component_register(
    SRCS "voice_assistant.cpp"
    INCLUDE_DIRS "include"
    REQUIRES inmp441 max98357a wake_word stt llm tts esp_timer
)
