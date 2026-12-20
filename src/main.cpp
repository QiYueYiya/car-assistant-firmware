#include <Arduino.h>

#include "app/AppContext.h"

static AppContext g_app;

void setup()
{
  g_app.begin();
}

void loop()
{
  g_app.loop();
}
